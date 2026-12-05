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
// the License.

#include "compiler/lir/mir-to-lir.h"

#include "compiler/checker/facts/signature-facts.h"
#include "compiler/ir/instance-identity.h"
#include "compiler/lir/mir-operand-type.h"
#include "compiler/mir/built-mir.h"
#include "compiler/mir/cfg-utils.h"
#include "compiler/type/semantic-type-data.h"
#include "compiler/type/semantic-type-store.h"
#include "zc/core/map.h"

namespace zomlang::compiler::lir {
namespace {

/// \brief Maps a primitive kind to its closed LIR integer carrier width.
///
/// Only the fixed-width signed and unsigned integer primitives lower in this
/// slice. Pointer-width `isize`/`usize`, floats, bool, char, and every
/// non-integer primitive are outside the scalar-integer initializer slice.
zc::Maybe<IntegerBitWidth> integerWidthFor(type::semantic::PrimitiveKind kind) noexcept {
  switch (kind) {
    case type::semantic::PrimitiveKind::Bool:
      return IntegerBitWidth::Bit1;
    case type::semantic::PrimitiveKind::I8:
    case type::semantic::PrimitiveKind::U8:
      return IntegerBitWidth::Bit8;
    case type::semantic::PrimitiveKind::I16:
    case type::semantic::PrimitiveKind::U16:
      return IntegerBitWidth::Bit16;
    case type::semantic::PrimitiveKind::I32:
    case type::semantic::PrimitiveKind::U32:
      return IntegerBitWidth::Bit32;
    case type::semantic::PrimitiveKind::I64:
    case type::semantic::PrimitiveKind::U64:
      return IntegerBitWidth::Bit64;
    default:
      return zc::none;
  }
}

/// \brief Returns the carrier bit count for a closed integer width.
uint32_t bitCountFor(IntegerBitWidth width) noexcept { return static_cast<uint32_t>(width); }

/// \brief Materializes the zero-extended value of a non-negative canonical integer.
///
/// The canonical magnitude is big-endian (most significant byte first). The
/// value is rejected when it is negative, when its magnitude exceeds the carrier
/// width, or when a set bit falls outside the carrier's bit count.
zc::Maybe<uint64_t> zeroExtendedBits(const checker::signature::CanonicalInteger& integer,
                                     IntegerBitWidth width) noexcept {
  if (integer.sign != checker::signature::IntegerSign::NonNegative) { return zc::none; }
  const auto magnitude = integer.magnitude.asPtr();
  if (magnitude.size() > sizeof(uint64_t)) { return zc::none; }
  uint64_t bits = 0;
  for (const auto byte : magnitude) { bits = (bits << 8) | static_cast<uint64_t>(byte); }
  const uint32_t bitCount = bitCountFor(width);
  if (bitCount < 64) {
    const uint64_t limit = (static_cast<uint64_t>(1) << bitCount);
    if (bits >= limit) { return zc::none; }
  }
  return bits;
}

/// \brief Materializes the two's complement bit pattern of a canonical integer.
///
/// Negative values are encoded as their two's complement representation within
/// the carrier width. The value is rejected when its magnitude exceeds the
/// carrier width or when the magnitude is zero for a negative sign.
zc::Maybe<uint64_t> signExtendedBits(const checker::signature::CanonicalInteger& integer,
                                     IntegerBitWidth width) noexcept {
  const auto magnitude = integer.magnitude.asPtr();
  if (magnitude.size() > sizeof(uint64_t)) { return zc::none; }
  uint64_t bits = 0;
  for (const auto byte : magnitude) { bits = (bits << 8) | static_cast<uint64_t>(byte); }
  const uint32_t bitCount = bitCountFor(width);
  if (integer.sign == checker::signature::IntegerSign::Negative) {
    if (bits == 0) { return zc::none; }
    if (bitCount < 64) {
      const uint64_t limit = (static_cast<uint64_t>(1) << bitCount);
      if (bits > limit) { return zc::none; }
      bits = (limit - bits) & (limit - 1);
    } else {
      bits = 0 - bits;
    }
  } else {
    if (bitCount < 64) {
      const uint64_t limit = (static_cast<uint64_t>(1) << bitCount);
      if (bits >= limit) { return zc::none; }
    }
  }
  return bits;
}

/// \brief Resolves the integer carrier for a semantic type owned by the store.
zc::Maybe<ValueType> integerCarrierFor(identity::SemanticTypeId type,
                                       const type::SemanticTypeStore& semanticTypes) {
  auto lookup = semanticTypes.get(type);
  if (!lookup.is<type::SemanticTypeLookup>()) { return zc::none; }
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  ZC_IF_SOME(primitive, data.primitiveKind()) {
    ZC_IF_SOME(width, integerWidthFor(primitive)) { return ValueType::integer(width); }
  }
  return zc::none;
}

/// \brief Resolves the float carrier for a semantic type owned by the store.
///
/// F32 lowers to Binary32 and F64 to Binary64. Every non-float primitive
/// fails closed.
zc::Maybe<ValueType> floatCarrierFor(identity::SemanticTypeId type,
                                     const type::SemanticTypeStore& semanticTypes) {
  auto lookup = semanticTypes.get(type);
  if (!lookup.is<type::SemanticTypeLookup>()) { return zc::none; }
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  ZC_IF_SOME(primitive, data.primitiveKind()) {
    if (primitive == type::semantic::PrimitiveKind::F32) {
      return ValueType::floating(FloatFormat::Binary32);
    }
    if (primitive == type::semantic::PrimitiveKind::F64) {
      return ValueType::floating(FloatFormat::Binary64);
    }
  }
  return zc::none;
}

/// \brief Materializes the IEEE-754 bit pattern of a canonical float into a carrier.
///
/// The canonical width must match the carrier format: Bits32 lowers only into a
/// Binary32 carrier and Bits64 only into a Binary64 carrier. `FloatConstant::from`
/// alone checks only the carrier kind, so a width/format mismatch would otherwise
/// reinterpret the bits in the wrong format.
zc::Maybe<FloatConstant> floatConstantFrom(const checker::signature::CanonicalFloat& value,
                                           ValueType carrier) noexcept {
  if (carrier.kind() != ValueTypeKind::Float) { return zc::none; }
  const bool widthMatchesCarrier =
      (value.width == checker::signature::CanonicalFloatWidth::Bits32 &&
       carrier.floatFormat() == FloatFormat::Binary32) ||
      (value.width == checker::signature::CanonicalFloatWidth::Bits64 &&
       carrier.floatFormat() == FloatFormat::Binary64);
  if (!widthMatchesCarrier) { return zc::none; }
  return FloatConstant::from(carrier, value.bits);
}

/// \brief Resolves the i1 carrier for a Bool semantic type owned by the store.
///
/// The boolean discriminant of the conditional lowers to a one-bit integer
/// carrier. A non-Bool type fails closed.
zc::Maybe<ValueType> boolCarrierFor(identity::SemanticTypeId type,
                                    const type::SemanticTypeStore& semanticTypes) {
  auto lookup = semanticTypes.get(type);
  if (!lookup.is<type::SemanticTypeLookup>()) { return zc::none; }
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  ZC_IF_SOME(primitive, data.primitiveKind()) {
    if (primitive == type::semantic::PrimitiveKind::Bool) {
      return ValueType::integer(IntegerBitWidth::Bit1);
    }
  }
  return zc::none;
}

/// \brief Resolves the i32 carrier for a nominal (enum) semantic type.
///
/// Enum variants lower to integer discriminants; the default representation
/// is i32. A non-nominal type fails closed. Struct types are nominal but
/// never appear as integer constants in the admitted lowering shapes, so the
/// integer-value check in lirOperandFor rejects them downstream.
zc::Maybe<ValueType> enumCarrierFor(identity::SemanticTypeId type,
                                    const type::SemanticTypeStore& semanticTypes) {
  auto lookup = semanticTypes.get(type);
  if (!lookup.is<type::SemanticTypeLookup>()) { return zc::none; }
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  if (!data.is<type::semantic::NominalTypeData>()) { return zc::none; }
  return ValueType::integer(IntegerBitWidth::Bit32);
}

/// \brief Resolves the aggregate carrier for a tuple-variant enum parameter.
///
/// A tuple-variant enum is laid out as a two-field aggregate: field 0 is the
/// tag (a 32-bit variant discriminant) and field 1 is the payload. The payload
/// carrier is derived from the function result type, which is the extracted
/// field type for a destructure arm. This admits the single-payload
/// tuple-variant destructure slice.
zc::Maybe<ValueType> enumAggregateCarrierFor(AggregateTypeTable& aggregateTypes,
                                             identity::SemanticTypeId type,
                                             const type::SemanticTypeStore& semanticTypes,
                                             identity::SemanticTypeId payloadType) {
  auto lookup = semanticTypes.get(type);
  if (!lookup.is<type::SemanticTypeLookup>()) { return zc::none; }
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  if (!data.is<type::semantic::NominalTypeData>()) { return zc::none; }
  auto payloadCarrier = integerCarrierFor(payloadType, semanticTypes);
  if (payloadCarrier == zc::none) { return zc::none; }
  auto tagCarrier = ValueType::integer(IntegerBitWidth::Bit32);
  if (tagCarrier == zc::none) { return zc::none; }
  zc::Vector<AggregateField> fields;
  fields.add(AggregateField(zc::str("tag"), zc::mv(ZC_REQUIRE_NONNULL(tagCarrier))));
  fields.add(AggregateField(zc::str("payload"), zc::mv(ZC_REQUIRE_NONNULL(payloadCarrier))));
  return aggregateTypes.intern(zc::mv(fields));
}

/// \brief Resolves the aggregate carrier for a nominal struct type whose
/// fields are given in the nominal aggregate rvalue's element order.
///
/// The carrier's field types follow the MIR NominalAggregate element order --
/// the source struct-literal property order preserved through HIR and MIR --
/// which is the same order the MIR builder assigns `MirExtractFieldRvalue`
/// indices from. Field names are metadata only.
zc::Maybe<ValueType> nominalAggregateCarrierFor(AggregateTypeTable& aggregateTypes,
                                                identity::SemanticTypeId type,
                                                const type::SemanticTypeStore& semanticTypes,
                                                const zc::Vector<ValueType>& elementCarriers) {
  auto lookup = semanticTypes.get(type);
  if (!lookup.is<type::SemanticTypeLookup>()) { return zc::none; }
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  if (!data.is<type::semantic::NominalTypeData>()) { return zc::none; }
  if (elementCarriers.empty()) { return zc::none; }
  zc::Vector<AggregateField> fields;
  for (size_t index = 0; index < elementCarriers.size(); ++index) {
    fields.add(AggregateField(zc::str("field", index), elementCarriers[index]));
  }
  return aggregateTypes.intern(zc::mv(fields));
}

/// \brief Selects the entry symbol for a caller function.
///
/// A parameter-free caller folds to the reserved no-argument `zom.module_init`
/// entry the runtime `_start` calls, so the module runs natively. A caller with
/// leading parameters keeps the index-independent `zom.caller` symbol and stays
/// object-only, since `_start` cannot bind arguments to it.
zc::String moduleEntrySymbol(size_t callerParameterCount) {
  return zc::heapString(callerParameterCount == 0 ? "zom.module_init" : "zom.caller");
}

/// \brief Resolves the opaque-pointer carrier for a shared reference type.
///
/// The implicit `this` receiver of a shared-receiver method is a const
/// reference; its physical carrier is a target pointer in address space zero.
/// Mutable references and every non-reference type fail closed in this slice.
zc::Maybe<bool> receiverReferenceIsMutable(identity::SemanticTypeId type,
                                           const type::SemanticTypeStore& semanticTypes) {
  auto lookup = semanticTypes.get(type);
  if (!lookup.is<type::SemanticTypeLookup>()) { return zc::none; }
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  if (!data.is<type::semantic::ReferenceTypeData>()) { return zc::none; }
  return data.get<type::semantic::ReferenceTypeData>().mutability ==
         type::semantic::Mutability::Mutable;
}

zc::Maybe<ValueType> receiverPointerCarrier(identity::SemanticTypeId type,
                                            const type::SemanticTypeStore& semanticTypes) {
  if (receiverReferenceIsMutable(type, semanticTypes) == zc::none) { return zc::none; }
  return ValueType::pointer(0);
}

/// \brief Resolves the zero-sized Unit carrier for a Unit-result method.
zc::Maybe<ValueType> unitCarrierFor(identity::SemanticTypeId type,
                                    const type::SemanticTypeStore& semanticTypes) {
  auto lookup = semanticTypes.get(type);
  if (!lookup.is<type::SemanticTypeLookup>()) { return zc::none; }
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  ZC_IF_SOME(primitive, data.primitiveKind()) {
    if (primitive == type::semantic::PrimitiveKind::Unit) { return ValueType::unit(); }
  }
  return zc::none;
}

/// \brief Resolves the opaque-pointer carrier for a Str result type.
///
/// A string literal return lowers to the address of a null-terminated global
/// string constant; its physical carrier is a target pointer in address space
/// zero. Every non-Str primitive fails closed in this slice.
zc::Maybe<ValueType> stringCarrierFor(identity::SemanticTypeId type,
                                      const type::SemanticTypeStore& semanticTypes) {
  auto lookup = semanticTypes.get(type);
  if (!lookup.is<type::SemanticTypeLookup>()) { return zc::none; }
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  ZC_IF_SOME(primitive, data.primitiveKind()) {
    if (primitive == type::semantic::PrimitiveKind::Str) { return ValueType::pointer(0); }
  }
  return zc::none;
}

/// \brief Maps a MIR relational operator to its LIR comparison operator.
ComparisonOp lirComparisonOpFor(const mir::MirComparisonRvalue& comparison,
                                const type::SemanticTypeStore& semanticTypes) {
  switch (comparison.op) {
    case mir::MirComparisonOperator::Eq:
      return ComparisonOp::Eq;
    case mir::MirComparisonOperator::Ne:
      return ComparisonOp::Ne;
    case mir::MirComparisonOperator::Lt:
      return isUnsignedIntegerOperand(comparison.left, semanticTypes) ? ComparisonOp::ULt
                                                                      : ComparisonOp::Lt;
    case mir::MirComparisonOperator::Le:
      return isUnsignedIntegerOperand(comparison.left, semanticTypes) ? ComparisonOp::ULe
                                                                      : ComparisonOp::Le;
    case mir::MirComparisonOperator::Gt:
      return isUnsignedIntegerOperand(comparison.left, semanticTypes) ? ComparisonOp::UGt
                                                                      : ComparisonOp::Gt;
    case mir::MirComparisonOperator::Ge:
      return isUnsignedIntegerOperand(comparison.left, semanticTypes) ? ComparisonOp::UGe
                                                                      : ComparisonOp::Ge;
  }
  return ComparisonOp::Eq;
}

/// \brief Maps a MIR arithmetic operator to its LIR arithmetic operator.
/// \return The LIR operator, or none for exponentiation, which has no integer
/// machine operation and stays outside the admitted lowering shapes.
zc::Maybe<ArithmeticOp> lirArithmeticOpFor(const mir::MirArithmeticRvalue& arithmetic,
                                           const type::SemanticTypeStore& semanticTypes) {
  switch (arithmetic.op) {
    case mir::MirArithmeticOperator::Add:
      return ArithmeticOp::Add;
    case mir::MirArithmeticOperator::Sub:
      return ArithmeticOp::Sub;
    case mir::MirArithmeticOperator::Mul:
      return ArithmeticOp::Mul;
    case mir::MirArithmeticOperator::Div:
      return isUnsignedIntegerOperand(arithmetic.left, semanticTypes) ? ArithmeticOp::UDiv
                                                                      : ArithmeticOp::Div;
    case mir::MirArithmeticOperator::Rem:
      return isUnsignedIntegerOperand(arithmetic.left, semanticTypes) ? ArithmeticOp::URem
                                                                      : ArithmeticOp::Rem;
    case mir::MirArithmeticOperator::Pow:
      return zc::none;
    case mir::MirArithmeticOperator::Shl:
      return ArithmeticOp::Shl;
    case mir::MirArithmeticOperator::Shr:
      return ArithmeticOp::Shr;
    case mir::MirArithmeticOperator::UShr:
      return ArithmeticOp::UShr;
    case mir::MirArithmeticOperator::BitAnd:
      return ArithmeticOp::BitAnd;
    case mir::MirArithmeticOperator::BitOr:
      return ArithmeticOp::BitOr;
    case mir::MirArithmeticOperator::BitXor:
      return ArithmeticOp::BitXor;
  }
  return zc::none;
}

/// \brief Resolves the scalar carrier for a semantic type: integer first, then
/// float.
///
/// A call whose callee returns its single parameter, or its own constant, is
/// carrier-agnostic: the same LIR functions serve an i32 and an f64 body, and
/// the LLVM translator already types parameters, `ReturnFloat`, and the call
/// result from the carrier. Every other type (aggregate, pointer, unit,
/// existential) has no scalar carrier and fails closed.
zc::Maybe<ValueType> scalarCarrierFor(identity::SemanticTypeId type,
                                      const type::SemanticTypeStore& semanticTypes) {
  auto integer = integerCarrierFor(type, semanticTypes);
  if (integer != zc::none) { return integer; }
  return floatCarrierFor(type, semanticTypes);
}

/// \brief Lowers a MIR operand (integer, boolean, or float constant, or a
/// parameter/body-local place-use) to a LIR operand of the given carrier.
/// \return The operand, or none for a constant whose kind does not match the
/// carrier, or a projected place.
zc::Maybe<Operand> lirOperandFor(const mir::MirOperand& operand, ValueType carrier) {
  if (operand.kind() == mir::MirOperandKind::Constant) {
    const auto boolean = operand.constantValue().value.booleanValue();
    if (boolean != zc::none) {
      if (carrier.kind() != ValueTypeKind::Integer ||
          carrier.integerWidth() != IntegerBitWidth::Bit1) {
        return zc::none;
      }
      auto constant = IntegerConstant::from(carrier, ZC_ASSERT_NONNULL(boolean) ? 1 : 0);
      if (constant == zc::none) { return zc::none; }
      return Operand::constant(ZC_REQUIRE_NONNULL(constant));
    }
    const auto integer = operand.constantValue().value.integerValue();
    if (integer != zc::none) {
      // Prefer zero extension for non-negative values; fall back to two's
      // complement sign extension for negative constants such as the -1 used
      // by bitwise-not desugaring.
      auto bits = zeroExtendedBits(ZC_REQUIRE_NONNULL(integer), carrier.integerWidth());
      if (bits == zc::none) {
        bits = signExtendedBits(ZC_REQUIRE_NONNULL(integer), carrier.integerWidth());
      }
      if (bits == zc::none) { return zc::none; }
      auto constant = IntegerConstant::from(carrier, ZC_REQUIRE_NONNULL(bits));
      if (constant == zc::none) { return zc::none; }
      return Operand::constant(ZC_REQUIRE_NONNULL(constant));
    }
    const auto floatValue = operand.constantValue().value.floatValue();
    if (floatValue != zc::none) {
      if (carrier.kind() != ValueTypeKind::Float) { return zc::none; }
      auto constant = FloatConstant::from(carrier, ZC_REQUIRE_NONNULL(floatValue).bits);
      if (constant == zc::none) { return zc::none; }
      return Operand::constant(ZC_REQUIRE_NONNULL(constant));
    }
    return zc::none;
  }
  if (operand.place().projections().size() != 0) { return zc::none; }
  return Operand::localUse(operand.place().local().ordinal());
}

}  // namespace

zc::Maybe<Module> MirToLirLowering::lowerScalarInitializer(
    const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes) {
  // Admit only the verified scalar module-initializer shape. We re-check the
  // structural facts here so lowering is total over its declared input and
  // fail-closed on anything else.
  if (function.kind != mir::MirFunctionKind::ModuleInitializer ||
      function.sourceScopes.size() != 1 || function.locals.size() != 1 ||
      function.blocks.size() != 1) {
    return zc::none;
  }

  const auto& local = function.locals[0];
  const auto& block = function.blocks[0];
  if (local.kind != mir::MirLocalKind::ModuleInitializerResult ||
      local.type != function.resultType || block.statements.size() != 2 ||
      block.statements[0].kind() != mir::MirStatementKind::StorageLive ||
      block.statements[1].kind() != mir::MirStatementKind::Assign) {
    return zc::none;
  }

  const auto& assignment = block.statements[1].assignmentValue();
  if (assignment.destination.local() != local.id ||
      assignment.value.kind() != mir::MirRvalueKind::Use ||
      assignment.value.useValue().operand.kind() != mir::MirOperandKind::Constant) {
    return zc::none;
  }
  const auto& constant = assignment.value.useValue().operand.constantValue();
  if (constant.type != function.resultType) { return zc::none; }

  if (block.terminator.kind() != mir::MirTerminatorKind::Return) { return zc::none; }
  const auto& returnValue = block.terminator.returnValue().value;
  if (returnValue == zc::none) { return zc::none; }
  bool returnsResultLocal = false;
  ZC_IF_SOME(value, returnValue) {
    returnsResultLocal = value.kind() != mir::MirOperandKind::Constant &&
                         value.place().local() == local.id &&
                         value.place().projections().size() == 0;
  }
  if (!returnsResultLocal) { return zc::none; }

  // Resolve the integer carrier and constant value.
  auto carrier = integerCarrierFor(function.resultType, semanticTypes);
  if (carrier == zc::none) { return zc::none; }
  const auto carrierValue = ZC_REQUIRE_NONNULL(carrier);

  const auto integer = constant.value.integerValue();
  if (integer == zc::none) { return zc::none; }
  // Prefer zero extension for non-negative values; fall back to two's
  // complement sign extension for a negative folded constant, the same rule
  // the operand path applies.
  auto bits = zeroExtendedBits(ZC_REQUIRE_NONNULL(integer), carrierValue.integerWidth());
  if (bits == zc::none) {
    bits = signExtendedBits(ZC_REQUIRE_NONNULL(integer), carrierValue.integerWidth());
  }
  if (bits == zc::none) { return zc::none; }

  auto lirConstant = IntegerConstant::from(carrierValue, ZC_REQUIRE_NONNULL(bits));
  if (lirConstant == zc::none) { return zc::none; }

  // Build the single entry block returning the constant.
  auto entryId = LirBlockId::fromOrdinal(1);
  if (entryId == zc::none) { return zc::none; }
  zc::Vector<BasicBlock> blocks;
  blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(entryId),
                        Terminator::returnInteger(ZC_REQUIRE_NONNULL(lirConstant))));

  // A module initializer has no user symbol name in this slice; use the stable
  // reserved ASCII runtime symbol for the module initializer entry.
  zc::Vector<Function> functions;
  functions.add(
      Function(function.owner, zc::heapString("zom.module_init"), carrierValue, zc::mv(blocks)));
  return Module(zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerScalarReturn(
    const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes) {
  // Admit the verified scalar literal-return shape: a standalone function with
  // no locals, one block, no statements (or only Enter/Exit unsafe-scope
  // boundary statements when the body is wrapped in an unsafe block), and a
  // Return of a constant. The constant is either a string (string literal
  // return) or an integer (scalar literal return, including compile-time-folded
  // float-to-int casts). We re-check the structural facts here so lowering is
  // total over its declared input and fail-closed on anything else.
  if (function.kind != mir::MirFunctionKind::Function ||
      (function.sourceScopes.size() != 1 && function.sourceScopes.size() != 2) ||
      function.locals.size() != 0 || function.blocks.size() != 1) {
    return zc::none;
  }

  const auto& block = function.blocks[0];
  // Unsafe scope boundary statements are semantically transparent for code
  // generation: they are ownership/safety markers with no runtime effect. A
  // function wrapped in an unsafe block carries exactly one Enter/Exit pair on
  // a child source scope.
  const bool hasUnsafeBlock = function.sourceScopes.size() == 2;
  if (hasUnsafeBlock) {
    if (block.statements.size() != 2 ||
        block.statements[0].kind() != mir::MirStatementKind::UnsafeScopeBoundary ||
        block.statements[1].kind() != mir::MirStatementKind::UnsafeScopeBoundary) {
      return zc::none;
    }
    const auto& enter = block.statements[0].unsafeScopeBoundaryValue();
    const auto& exit = block.statements[1].unsafeScopeBoundaryValue();
    if (enter.kind != mir::MirUnsafeScopeBoundaryKind::Enter ||
        exit.kind != mir::MirUnsafeScopeBoundaryKind::Exit || enter.scope != exit.scope) {
      return zc::none;
    }
  } else if (block.statements.size() != 0) {
    return zc::none;
  }
  if (block.terminator.kind() != mir::MirTerminatorKind::Return) { return zc::none; }

  const auto& returnValue = block.terminator.returnValue().value;
  if (returnValue == zc::none) { return zc::none; }

  const mir::MirConstantOperand* constant = nullptr;
  ZC_IF_SOME(value, returnValue) {
    if (value.kind() != mir::MirOperandKind::Constant) { return zc::none; }
    constant = &value.constantValue();
    if (constant->type != function.resultType) { return zc::none; }
  }
  if (constant == nullptr) { return zc::none; }

  // Build the single entry block returning the constant. The carrier and
  // terminator kind depend on the constant's value type.
  auto entryId = LirBlockId::fromOrdinal(1);
  if (entryId == zc::none) { return zc::none; }
  zc::Vector<BasicBlock> blocks;

  auto stringBytes = constant->value.stringValue();
  if (stringBytes != zc::none) {
    auto carrier = stringCarrierFor(function.resultType, semanticTypes);
    if (carrier == zc::none) { return zc::none; }
    const auto carrierValue = ZC_REQUIRE_NONNULL(carrier);
    const auto bytes = ZC_REQUIRE_NONNULL(stringBytes);
    zc::Vector<uint8_t> lirBytes;
    lirBytes.reserve(bytes.size());
    for (const auto byte : bytes) { lirBytes.add(byte); }
    auto lirConstant = StringConstant::from(carrierValue, zc::mv(lirBytes));
    if (lirConstant == zc::none) { return zc::none; }
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(entryId),
                          Terminator::returnString(ZC_REQUIRE_NONNULL(zc::mv(lirConstant)))));
    zc::Vector<Function> functions;
    functions.add(Function(function.owner, moduleEntrySymbol(0), carrierValue, zc::mv(blocks)));
    return Module(zc::mv(functions));
  }

  // A boolean constant has no integer value in the canonical representation,
  // so it needs its own branch; its carrier is the one-bit integer the LLVM
  // translator uses for Bit1.
  auto booleanValue = constant->value.booleanValue();
  if (booleanValue != zc::none) {
    auto carrier = boolCarrierFor(function.resultType, semanticTypes);
    if (carrier == zc::none) { return zc::none; }
    const auto carrierValue = ZC_REQUIRE_NONNULL(carrier);
    auto lirConstant = IntegerConstant::from(carrierValue, ZC_ASSERT_NONNULL(booleanValue) ? 1 : 0);
    if (lirConstant == zc::none) { return zc::none; }
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(entryId),
                          Terminator::returnInteger(ZC_REQUIRE_NONNULL(lirConstant))));
    zc::Vector<Function> functions;
    functions.add(Function(function.owner, moduleEntrySymbol(0), carrierValue, zc::mv(blocks)));
    return Module(zc::mv(functions));
  }

  auto integer = constant->value.integerValue();
  if (integer != zc::none) {
    auto carrier = integerCarrierFor(function.resultType, semanticTypes);
    if (carrier == zc::none) { return zc::none; }
    const auto carrierValue = ZC_REQUIRE_NONNULL(carrier);
    // Prefer zero extension for non-negative values; fall back to two's
    // complement sign extension for a negative constant, the same rule the
    // operand path applies.
    auto bits = zeroExtendedBits(ZC_REQUIRE_NONNULL(integer), carrierValue.integerWidth());
    if (bits == zc::none) {
      bits = signExtendedBits(ZC_REQUIRE_NONNULL(integer), carrierValue.integerWidth());
    }
    if (bits == zc::none) { return zc::none; }
    auto lirConstant = IntegerConstant::from(carrierValue, ZC_REQUIRE_NONNULL(bits));
    if (lirConstant == zc::none) { return zc::none; }
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(entryId),
                          Terminator::returnInteger(ZC_REQUIRE_NONNULL(zc::mv(lirConstant)))));
    zc::Vector<Function> functions;
    functions.add(Function(function.owner, moduleEntrySymbol(0), carrierValue, zc::mv(blocks)));
    return Module(zc::mv(functions));
  }

  auto floatValue = constant->value.floatValue();
  if (floatValue != zc::none) {
    auto carrier = floatCarrierFor(function.resultType, semanticTypes);
    if (carrier == zc::none) { return zc::none; }
    const auto carrierValue = ZC_REQUIRE_NONNULL(carrier);
    auto lirConstant = floatConstantFrom(ZC_REQUIRE_NONNULL(floatValue), carrierValue);
    if (lirConstant == zc::none) { return zc::none; }
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(entryId),
                          Terminator::returnFloat(ZC_REQUIRE_NONNULL(zc::mv(lirConstant)))));
    zc::Vector<Function> functions;
    functions.add(Function(function.owner, moduleEntrySymbol(0), carrierValue, zc::mv(blocks)));
    return Module(zc::mv(functions));
  }

  return zc::none;
}

zc::Maybe<Module> MirToLirLowering::lowerRawDereferenceReturn(
    const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes) {
  // Admit the verified raw-pointer dereference return shape: a standalone
  // function with one raw-pointer Parameter local followed by the result local,
  // two source scopes (root plus one unsafe child), and a single block whose
  // statements are the Enter boundary, the storage and load of the pointee into
  // the result local, and the Exit boundary, whose terminator returns the
  // result local. We re-check the structural facts here so lowering is total
  // over its declared input and fail-closed on anything else.
  if (function.kind != mir::MirFunctionKind::Function || function.sourceScopes.size() != 2 ||
      function.locals.size() != 2 || function.blocks.size() != 1) {
    return zc::none;
  }

  const auto& paramLocal = function.locals[0];
  const auto& resultLocal = function.locals[1];
  if (paramLocal.kind != mir::MirLocalKind::Parameter || paramLocal.id.ordinal() != 1) {
    return zc::none;
  }
  if (resultLocal.kind != mir::MirLocalKind::FunctionResult || resultLocal.id.ordinal() != 2) {
    return zc::none;
  }

  // The parameter must carry a raw-pointer type; its physical carrier is a
  // target pointer in address space zero.
  auto paramLookup = semanticTypes.get(paramLocal.type);
  if (!paramLookup.is<type::SemanticTypeLookup>()) { return zc::none; }
  const auto& paramData = paramLookup.get<type::SemanticTypeLookup>().data();
  if (!paramData.is<type::semantic::RawPointerTypeData>()) { return zc::none; }

  const auto& block = function.blocks[0];
  // Unsafe scope boundary statements are semantically transparent for code
  // generation: they are ownership/safety markers with no runtime effect. The
  // pointee read sits between Enter and Exit so the ownership overlay can
  // acknowledge it inside the unsafe region.
  if (block.statements.size() != 4 ||
      block.statements[0].kind() != mir::MirStatementKind::UnsafeScopeBoundary ||
      block.statements[1].kind() != mir::MirStatementKind::StorageLive ||
      block.statements[2].kind() != mir::MirStatementKind::Assign ||
      block.statements[3].kind() != mir::MirStatementKind::UnsafeScopeBoundary) {
    return zc::none;
  }
  const auto& enter = block.statements[0].unsafeScopeBoundaryValue();
  const auto& exit = block.statements[3].unsafeScopeBoundaryValue();
  if (enter.kind != mir::MirUnsafeScopeBoundaryKind::Enter ||
      exit.kind != mir::MirUnsafeScopeBoundaryKind::Exit || enter.scope != exit.scope) {
    return zc::none;
  }
  if (block.statements[1].storageLocal() != resultLocal.id) { return zc::none; }

  // The read assign writes the result local from a place-use rooted at the
  // parameter local through a single [Dereference] projection.
  const auto& read = block.statements[2].assignmentValue();
  if (read.initialization != mir::MirInitializationKind::Initialize) { return zc::none; }
  if (read.destination.local() != resultLocal.id || read.destination.projections().size() != 0) {
    return zc::none;
  }
  if (read.value.kind() != mir::MirRvalueKind::Use) { return zc::none; }
  const auto& readOperand = read.value.useValue().operand;
  if (readOperand.kind() == mir::MirOperandKind::Constant) { return zc::none; }
  const auto& readPlace = readOperand.place();
  if (readPlace.local() != paramLocal.id || readPlace.projections().size() != 1 ||
      readPlace.projections()[0].kind() != mir::MirProjectionKind::Dereference) {
    return zc::none;
  }

  if (block.terminator.kind() != mir::MirTerminatorKind::Return) { return zc::none; }
  const auto& returnValue = block.terminator.returnValue().value;
  if (returnValue == zc::none) { return zc::none; }

  // The terminator returns the result local directly.
  ZC_IF_SOME(value, returnValue) {
    if (value.kind() == mir::MirOperandKind::Constant) { return zc::none; }
    const auto& place = value.place();
    if (place.local() != resultLocal.id || place.projections().size() != 0) { return zc::none; }
  }

  // Resolve the pointee (function result) carrier as an integer width.
  auto resultCarrier = integerCarrierFor(function.resultType, semanticTypes);
  if (resultCarrier == zc::none) { return zc::none; }
  const auto resultCarrierValue = ZC_REQUIRE_NONNULL(resultCarrier);

  // The raw-pointer parameter lowers to a pointer carrier local. The
  // dereference is an offset-zero load through that pointer slot into a
  // synthesized integer destination, which the block returns.
  const uint32_t paramOrdinal = paramLocal.id.ordinal();
  const uint32_t resultOrdinal = paramOrdinal + 1;
  auto entryId = LirBlockId::fromOrdinal(1);
  if (entryId == zc::none) { return zc::none; }

  zc::Vector<Statement> statements;
  statements.add(Statement::loadField(resultOrdinal, paramOrdinal, /*fieldOffsetBytes=*/0));
  zc::Vector<BasicBlock> blocks;
  blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(entryId), zc::mv(statements),
                        Terminator::returnLocal(resultOrdinal)));

  zc::Vector<Local> parameters;
  parameters.add(Local(paramOrdinal, ValueType::pointer(0)));
  zc::Vector<Local> locals;
  locals.add(Local(resultOrdinal, resultCarrierValue));

  zc::Vector<Function> functions;
  functions.add(Function(function.owner, zc::heapString("zom.raw_deref"), resultCarrierValue,
                         zc::mv(parameters), zc::mv(locals), zc::mv(blocks)));
  return Module(zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerRawPointerWriteReturn(
    const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes) {
  // Admit the verified raw-pointer write-read shape: a standalone function
  // with one raw-pointer Parameter local, three source scopes (root plus two
  // unsafe children), and a single block whose five statements are the
  // Enter/Exit unsafe-scope boundary pairs for the write and return regions
  // and an Assign(Overwrite, [Dereference], constant) between them, and whose
  // terminator returns a place-use of the parameter through a single
  // [Dereference] projection. We re-check the structural facts here so
  // lowering is total over its declared input and fail-closed on anything else.
  if (function.kind != mir::MirFunctionKind::Function || function.sourceScopes.size() != 3 ||
      function.locals.size() != 2 || function.blocks.size() != 1) {
    return zc::none;
  }

  const auto& paramLocal = function.locals[0];
  const auto& resultLocal = function.locals[1];
  if (paramLocal.kind != mir::MirLocalKind::Parameter || paramLocal.id.ordinal() != 1) {
    return zc::none;
  }
  if (resultLocal.kind != mir::MirLocalKind::FunctionResult || resultLocal.id.ordinal() != 2) {
    return zc::none;
  }

  // The parameter must carry a raw-pointer type; its physical carrier is a
  // target pointer in address space zero.
  auto paramLookup = semanticTypes.get(paramLocal.type);
  if (!paramLookup.is<type::SemanticTypeLookup>()) { return zc::none; }
  const auto& paramData = paramLookup.get<type::SemanticTypeLookup>().data();
  if (!paramData.is<type::semantic::RawPointerTypeData>()) { return zc::none; }

  const auto& block = function.blocks[0];
  // Unsafe scope boundary statements are semantically transparent for code
  // generation: they are ownership/safety markers with no runtime effect.
  if (block.statements.size() != 7 ||
      block.statements[0].kind() != mir::MirStatementKind::UnsafeScopeBoundary ||
      block.statements[1].kind() != mir::MirStatementKind::Assign ||
      block.statements[2].kind() != mir::MirStatementKind::UnsafeScopeBoundary ||
      block.statements[3].kind() != mir::MirStatementKind::UnsafeScopeBoundary ||
      block.statements[4].kind() != mir::MirStatementKind::StorageLive ||
      block.statements[5].kind() != mir::MirStatementKind::Assign ||
      block.statements[6].kind() != mir::MirStatementKind::UnsafeScopeBoundary) {
    return zc::none;
  }
  if (block.statements[0].unsafeScopeBoundaryValue().kind !=
          mir::MirUnsafeScopeBoundaryKind::Enter ||
      block.statements[2].unsafeScopeBoundaryValue().kind !=
          mir::MirUnsafeScopeBoundaryKind::Exit ||
      block.statements[3].unsafeScopeBoundaryValue().kind !=
          mir::MirUnsafeScopeBoundaryKind::Enter ||
      block.statements[6].unsafeScopeBoundaryValue().kind !=
          mir::MirUnsafeScopeBoundaryKind::Exit) {
    return zc::none;
  }
  if (block.statements[4].storageLocal() != resultLocal.id) { return zc::none; }

  // Extract the write constant from the write assign statement's rvalue.
  const auto& assign = block.statements[1].assignmentValue();
  if (assign.initialization != mir::MirInitializationKind::Overwrite) { return zc::none; }
  if (assign.value.kind() != mir::MirRvalueKind::Use) { return zc::none; }
  const auto& useRvalue = assign.value.useValue();
  if (useRvalue.operand.kind() != mir::MirOperandKind::Constant) { return zc::none; }
  const auto& constant = useRvalue.operand.constantValue();
  if (constant.type != function.resultType) { return zc::none; }

  if (block.terminator.kind() != mir::MirTerminatorKind::Return) { return zc::none; }
  const auto& returnValue = block.terminator.returnValue().value;
  if (returnValue == zc::none) { return zc::none; }

  // The read assign stores the pointee place-use into the result local.
  const auto& read = block.statements[5].assignmentValue();
  if (read.initialization != mir::MirInitializationKind::Initialize) { return zc::none; }
  if (read.destination.local() != resultLocal.id || read.destination.projections().size() != 0) {
    return zc::none;
  }
  if (read.value.kind() != mir::MirRvalueKind::Use) { return zc::none; }
  const auto& readOperand = read.value.useValue().operand;
  if (readOperand.kind() == mir::MirOperandKind::Constant) { return zc::none; }
  const auto& readPlace = readOperand.place();
  if (readPlace.local() != paramLocal.id || readPlace.projections().size() != 1 ||
      readPlace.projections()[0].kind() != mir::MirProjectionKind::Dereference) {
    return zc::none;
  }

  // The terminator returns the result local directly.
  ZC_IF_SOME(value, returnValue) {
    if (value.kind() == mir::MirOperandKind::Constant) { return zc::none; }
    const auto& place = value.place();
    if (place.local() != resultLocal.id || place.projections().size() != 0) { return zc::none; }
  }

  // Resolve the pointee (function result) carrier as an integer width.
  auto resultCarrier = integerCarrierFor(function.resultType, semanticTypes);
  if (resultCarrier == zc::none) { return zc::none; }
  const auto resultCarrierValue = ZC_REQUIRE_NONNULL(resultCarrier);

  // Materialize the write constant as an LIR integer constant.
  auto integer = constant.value.integerValue();
  if (integer == zc::none) { return zc::none; }
  auto bits = zeroExtendedBits(ZC_REQUIRE_NONNULL(integer), resultCarrierValue.integerWidth());
  if (bits == zc::none) { return zc::none; }
  auto lirConstant = IntegerConstant::from(resultCarrierValue, ZC_REQUIRE_NONNULL(bits));
  if (lirConstant == zc::none) { return zc::none; }

  // The raw-pointer parameter lowers to a pointer carrier local. The write is
  // an offset-zero StoreField of the constant through that pointer slot; the
  // read is an offset-zero LoadField into an integer carrier destination that
  // the block returns.
  const uint32_t paramOrdinal = paramLocal.id.ordinal();
  const uint32_t resultOrdinal = paramOrdinal + 1;
  auto entryId = LirBlockId::fromOrdinal(1);
  if (entryId == zc::none) { return zc::none; }

  zc::Vector<Statement> statements;
  statements.add(Statement::storeField(paramOrdinal,
                                       Operand::constant(ZC_REQUIRE_NONNULL(zc::mv(lirConstant))),
                                       /*fieldOffsetBytes=*/0));
  statements.add(Statement::loadField(resultOrdinal, paramOrdinal, /*fieldOffsetBytes=*/0));
  zc::Vector<BasicBlock> blocks;
  blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(entryId), zc::mv(statements),
                        Terminator::returnLocal(resultOrdinal)));

  zc::Vector<Local> parameters;
  parameters.add(Local(paramOrdinal, ValueType::pointer(0)));
  zc::Vector<Local> locals;
  locals.add(Local(resultOrdinal, resultCarrierValue));

  zc::Vector<Function> functions;
  functions.add(Function(function.owner, zc::heapString("zom.raw_deref"), resultCarrierValue,
                         zc::mv(parameters), zc::mv(locals), zc::mv(blocks)));
  return Module(zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerEmptyBodyVoidFunction(
    const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes) {
  // Admit the verified void-body shapes: a standalone function with one source
  // scope, one block, and a ReturnVoid terminator. Two body shapes are admitted:
  //   1. Empty body (`deinit() { }`): zero locals, zero statements.
  //   2. Void-let body (`deinit() { let x: T = <lit>; ... }`): N user locals,
  //      each with StorageLive + Assign(Use constant). The dead locals are
  //      folded away.
  // The callable result is Unit and no value is materialized in either shape.
  if (function.kind != mir::MirFunctionKind::Function || function.sourceScopes.size() != 1 ||
      function.blocks.size() != 1) {
    return zc::none;
  }
  const auto& block = function.blocks[0];
  if (block.terminator.kind() != mir::MirTerminatorKind::Return) { return zc::none; }
  if (block.terminator.returnValue().value != zc::none) { return zc::none; }
  const bool isEmptyBody = function.locals.size() == 0 && block.statements.size() == 0;
  bool isVoidLetBody = !isEmptyBody && function.locals.size() >= 1 &&
                       block.statements.size() == 2 * function.locals.size();
  if (isVoidLetBody) {
    for (size_t i = 0; i < function.locals.size(); ++i) {
      if (function.locals[i].kind != mir::MirLocalKind::UserLocal ||
          block.statements[2 * i].kind() != mir::MirStatementKind::StorageLive ||
          block.statements[2 * i + 1].kind() != mir::MirStatementKind::Assign) {
        isVoidLetBody = false;
        break;
      }
    }
  }
  if (!isEmptyBody && !isVoidLetBody) { return zc::none; }

  auto entryId = LirBlockId::fromOrdinal(1);
  if (entryId == zc::none) { return zc::none; }
  zc::Vector<BasicBlock> blocks;
  blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(entryId), Terminator::returnVoid()));
  zc::Vector<Function> functions;
  functions.add(Function(function.owner, zc::heapString("zom.destructor"), ValueType::unit(),
                         zc::mv(blocks)));
  return Module(zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerScalarConstantReturn(
    const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes) {
  // Admit the verified scalar constant-return fold shape: a standalone function
  // with one user local, one block of StorageLive + Assign(Use constant), and a
  // place-copy Return of that local. The constant is folded into a
  // ReturnInteger terminator, so the source local is not declared in LIR.
  if (function.kind != mir::MirFunctionKind::Function || function.sourceScopes.size() != 1 ||
      function.locals.size() != 1 || function.blocks.size() != 1) {
    return zc::none;
  }

  const auto& local = function.locals[0];
  const auto& block = function.blocks[0];
  if (local.kind != mir::MirLocalKind::UserLocal || local.type != function.resultType ||
      block.statements.size() != 2 ||
      block.statements[0].kind() != mir::MirStatementKind::StorageLive ||
      block.statements[1].kind() != mir::MirStatementKind::Assign) {
    return zc::none;
  }

  const auto& assignment = block.statements[1].assignmentValue();
  if (assignment.destination.local() != local.id ||
      assignment.destination.projections().size() != 0 ||
      assignment.value.kind() != mir::MirRvalueKind::Use ||
      assignment.value.useValue().operand.kind() != mir::MirOperandKind::Constant) {
    return zc::none;
  }
  const auto& constant = assignment.value.useValue().operand.constantValue();
  if (constant.type != function.resultType) { return zc::none; }

  if (block.terminator.kind() != mir::MirTerminatorKind::Return) { return zc::none; }
  const auto& returnValue = block.terminator.returnValue().value;
  if (returnValue == zc::none) { return zc::none; }
  bool returnsLocal = false;
  ZC_IF_SOME(value, returnValue) {
    returnsLocal = value.kind() != mir::MirOperandKind::Constant &&
                   value.place().local() == local.id && value.place().projections().size() == 0;
  }
  if (!returnsLocal) { return zc::none; }

  // Build the single entry block returning the constant. The source local is
  // folded into the terminator and not declared in LIR. The carrier and
  // terminator kind depend on the constant's value type.
  auto entryId = LirBlockId::fromOrdinal(1);
  if (entryId == zc::none) { return zc::none; }
  zc::Vector<BasicBlock> blocks;

  auto stringBytes = constant.value.stringValue();
  if (stringBytes != zc::none) {
    auto carrier = stringCarrierFor(function.resultType, semanticTypes);
    if (carrier == zc::none) { return zc::none; }
    const auto carrierValue = ZC_REQUIRE_NONNULL(carrier);
    const auto bytes = ZC_REQUIRE_NONNULL(stringBytes);
    zc::Vector<uint8_t> lirBytes;
    lirBytes.reserve(bytes.size());
    for (const auto byte : bytes) { lirBytes.add(byte); }
    auto lirConstant = StringConstant::from(carrierValue, zc::mv(lirBytes));
    if (lirConstant == zc::none) { return zc::none; }
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(entryId),
                          Terminator::returnString(ZC_REQUIRE_NONNULL(zc::mv(lirConstant)))));
    zc::Vector<Function> functions;
    functions.add(
        Function(function.owner, zc::heapString("zom.module_init"), carrierValue, zc::mv(blocks)));
    return Module(zc::mv(functions));
  }

  // Boolean constants lower to i1 integer constants.
  auto boolean = constant.value.booleanValue();
  if (boolean != zc::none) {
    auto carrier = boolCarrierFor(function.resultType, semanticTypes);
    if (carrier == zc::none) { return zc::none; }
    const auto carrierValue = ZC_REQUIRE_NONNULL(carrier);
    auto lirConstant = IntegerConstant::from(carrierValue, ZC_ASSERT_NONNULL(boolean) ? 1 : 0);
    if (lirConstant == zc::none) { return zc::none; }
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(entryId),
                          Terminator::returnInteger(ZC_REQUIRE_NONNULL(lirConstant))));
    zc::Vector<Function> functions;
    functions.add(
        Function(function.owner, zc::heapString("zom.module_init"), carrierValue, zc::mv(blocks)));
    return Module(zc::mv(functions));
  }

  // Floating-point constants lower to their IEEE-754 carrier format.
  auto floatValue = constant.value.floatValue();
  if (floatValue != zc::none) {
    auto carrier = floatCarrierFor(function.resultType, semanticTypes);
    if (carrier == zc::none) { return zc::none; }
    const auto carrierValue = ZC_REQUIRE_NONNULL(carrier);
    auto lirConstant = floatConstantFrom(ZC_REQUIRE_NONNULL(floatValue), carrierValue);
    if (lirConstant == zc::none) { return zc::none; }
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(entryId),
                          Terminator::returnFloat(ZC_REQUIRE_NONNULL(zc::mv(lirConstant)))));
    zc::Vector<Function> functions;
    functions.add(
        Function(function.owner, zc::heapString("zom.module_init"), carrierValue, zc::mv(blocks)));
    return Module(zc::mv(functions));
  }

  // Resolve the integer carrier and constant value.
  auto carrier = integerCarrierFor(function.resultType, semanticTypes);
  if (carrier == zc::none) { return zc::none; }
  const auto carrierValue = ZC_REQUIRE_NONNULL(carrier);

  const auto integer = constant.value.integerValue();
  if (integer == zc::none) { return zc::none; }
  // Prefer zero extension for non-negative values; fall back to two's
  // complement sign extension for a negative folded constant, the same rule
  // the operand path applies.
  auto bits = zeroExtendedBits(ZC_REQUIRE_NONNULL(integer), carrierValue.integerWidth());
  if (bits == zc::none) {
    bits = signExtendedBits(ZC_REQUIRE_NONNULL(integer), carrierValue.integerWidth());
  }
  if (bits == zc::none) { return zc::none; }

  auto lirConstant = IntegerConstant::from(carrierValue, ZC_REQUIRE_NONNULL(bits));
  if (lirConstant == zc::none) { return zc::none; }

  blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(entryId),
                        Terminator::returnInteger(ZC_REQUIRE_NONNULL(lirConstant))));

  // A zero-parameter function folds to the reserved no-argument
  // `zom.module_init` entry the runtime `_start` calls.
  zc::Vector<Function> functions;
  functions.add(
      Function(function.owner, zc::heapString("zom.module_init"), carrierValue, zc::mv(blocks)));
  return Module(zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerArrayIndexFoldReturn(
    const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes) {
  // Admit the verified array-literal constant-index fold shape: a standalone
  // function with one user local of an array type, one source scope, one block
  // whose sole statement is StorageLive, and a Return of a constant. The array
  // index was folded at body-checker level, so the local is never read and the
  // LIR emits only the folded constant return. We re-check the structural
  // facts here so lowering is total over its declared input and fail-closed on
  // anything else.
  if (function.kind != mir::MirFunctionKind::Function || function.sourceScopes.size() != 1 ||
      function.locals.size() != 1 || function.blocks.size() != 1) {
    return zc::none;
  }

  const auto& local = function.locals[0];
  const auto& block = function.blocks[0];
  if (local.kind != mir::MirLocalKind::UserLocal || local.type == function.resultType ||
      block.statements.size() != 1 ||
      block.statements[0].kind() != mir::MirStatementKind::StorageLive ||
      block.statements[0].storageLocal() != local.id) {
    return zc::none;
  }

  if (block.terminator.kind() != mir::MirTerminatorKind::Return) { return zc::none; }
  const auto& returnValue = block.terminator.returnValue().value;
  if (returnValue == zc::none) { return zc::none; }

  const mir::MirConstantOperand* constant = nullptr;
  ZC_IF_SOME(value, returnValue) {
    if (value.kind() != mir::MirOperandKind::Constant) { return zc::none; }
    constant = &value.constantValue();
    if (constant->type != function.resultType) { return zc::none; }
  }
  if (constant == nullptr) { return zc::none; }

  // Build the single entry block returning the constant. The array local is
  // never read and is not declared in LIR.
  auto entryId = LirBlockId::fromOrdinal(1);
  if (entryId == zc::none) { return zc::none; }
  zc::Vector<BasicBlock> blocks;

  auto integer = constant->value.integerValue();
  if (integer == zc::none) { return zc::none; }
  auto carrier = integerCarrierFor(function.resultType, semanticTypes);
  if (carrier == zc::none) { return zc::none; }
  const auto carrierValue = ZC_REQUIRE_NONNULL(carrier);
  auto bits = zeroExtendedBits(ZC_REQUIRE_NONNULL(integer), carrierValue.integerWidth());
  if (bits == zc::none) { return zc::none; }
  auto lirConstant = IntegerConstant::from(carrierValue, ZC_REQUIRE_NONNULL(bits));
  if (lirConstant == zc::none) { return zc::none; }
  blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(entryId),
                        Terminator::returnInteger(ZC_REQUIRE_NONNULL(zc::mv(lirConstant)))));
  zc::Vector<Function> functions;
  functions.add(Function(function.owner, moduleEntrySymbol(0), carrierValue, zc::mv(blocks)));
  return Module(zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerAggregateFieldInitializer(
    const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes) {
  // Admit only the verified struct-local field-return shape. We re-check the
  // structural facts here so lowering is total over its declared input and
  // fail-closed on anything else.
  if (function.kind != mir::MirFunctionKind::Function || function.sourceScopes.size() != 1 ||
      function.locals.size() != 1 || function.blocks.size() != 1) {
    return zc::none;
  }

  const auto& local = function.locals[0];
  const auto& block = function.blocks[0];
  if (local.kind != mir::MirLocalKind::UserLocal || block.statements.size() != 2 ||
      block.statements[0].kind() != mir::MirStatementKind::StorageLive ||
      block.statements[1].kind() != mir::MirStatementKind::Assign) {
    return zc::none;
  }

  // The assignment must construct the whole struct local from a nominal
  // aggregate whose every element is a constant.
  const auto& assignment = block.statements[1].assignmentValue();
  if (assignment.destination.local() != local.id ||
      assignment.destination.projections().size() != 0 ||
      assignment.value.kind() != mir::MirRvalueKind::NominalAggregate) {
    return zc::none;
  }
  const auto& aggregate = assignment.value.nominalAggregateValue();

  // The return must be a copy of exactly one field projection of the struct
  // local; that field selects which constant element becomes the result.
  if (block.terminator.kind() != mir::MirTerminatorKind::Return) { return zc::none; }
  const auto& returnValue = block.terminator.returnValue().value;
  if (returnValue == zc::none) { return zc::none; }
  zc::Maybe<identity::DefId> selectedField;
  ZC_IF_SOME(value, returnValue) {
    if (value.kind() == mir::MirOperandKind::Constant || value.place().local() != local.id ||
        value.place().projections().size() != 1) {
      return zc::none;
    }
    const auto& projection = value.place().projections()[0];
    if (projection.kind() != mir::MirProjectionKind::Field ||
        projection.resultType() != function.resultType) {
      return zc::none;
    }
    selectedField = projection.fieldValue().field;
  }
  if (selectedField == zc::none) { return zc::none; }
  const auto field = ZC_REQUIRE_NONNULL(selectedField);

  // Resolve the selected element's constant value. The field read is folded at
  // lowering time, so no struct is materialized in LIR.
  zc::Maybe<const mir::MirOperand&> selectedOperand;
  for (const auto& element : aggregate.elements) {
    if (element.field == field) { selectedOperand = element.operand; }
  }
  if (selectedOperand == zc::none) { return zc::none; }
  const auto& operand = ZC_REQUIRE_NONNULL(selectedOperand);
  if (operand.kind() != mir::MirOperandKind::Constant) { return zc::none; }
  const auto& constant = operand.constantValue();
  if (constant.type != function.resultType) { return zc::none; }

  // Resolve the integer carrier and materialize the folded field value.
  auto carrier = integerCarrierFor(function.resultType, semanticTypes);
  if (carrier == zc::none) { return zc::none; }
  const auto carrierValue = ZC_REQUIRE_NONNULL(carrier);

  const auto integer = constant.value.integerValue();
  if (integer == zc::none) { return zc::none; }
  auto bits = zeroExtendedBits(ZC_REQUIRE_NONNULL(integer), carrierValue.integerWidth());
  if (bits == zc::none) { return zc::none; }

  auto lirConstant = IntegerConstant::from(carrierValue, ZC_REQUIRE_NONNULL(bits));
  if (lirConstant == zc::none) { return zc::none; }

  // Build the single entry block returning the folded field value.
  auto entryId = LirBlockId::fromOrdinal(1);
  if (entryId == zc::none) { return zc::none; }
  zc::Vector<BasicBlock> blocks;
  blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(entryId),
                        Terminator::returnInteger(ZC_REQUIRE_NONNULL(lirConstant))));

  // Reuse the stable reserved module-initializer entry symbol so the folded
  // result slots into the existing translate/emit/execute path.
  zc::Vector<Function> functions;
  functions.add(
      Function(function.owner, zc::heapString("zom.module_init"), carrierValue, zc::mv(blocks)));
  return Module(zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerAggregateReturn(
    const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes) {
  // Admit only the verified whole-struct constant-return shape. We re-check
  // the structural facts here so lowering is total over its declared input and
  // fail-closed otherwise.
  if (function.kind != mir::MirFunctionKind::Function || function.sourceScopes.size() != 1 ||
      function.locals.size() != 1 || function.blocks.size() != 1) {
    return zc::none;
  }

  const auto& local = function.locals[0];
  const auto& block = function.blocks[0];
  if ((local.kind != mir::MirLocalKind::UserLocal && local.kind != mir::MirLocalKind::Temporary) ||
      block.statements.size() != 2 ||
      block.statements[0].kind() != mir::MirStatementKind::StorageLive ||
      block.statements[1].kind() != mir::MirStatementKind::Assign) {
    return zc::none;
  }

  // The assignment must construct the whole struct local from a nominal aggregate.
  const auto& assignment = block.statements[1].assignmentValue();
  if (assignment.destination.local() != local.id ||
      assignment.destination.projections().size() != 0 ||
      assignment.value.kind() != mir::MirRvalueKind::NominalAggregate) {
    return zc::none;
  }
  const auto& aggregate = assignment.value.nominalAggregateValue();

  // The return must copy the whole struct local: a place-use of the local with no
  // projections. A field projection here is the field-return shape lowered
  // elsewhere, so it is rejected.
  if (block.terminator.kind() != mir::MirTerminatorKind::Return) { return zc::none; }
  const auto& returnValue = block.terminator.returnValue().value;
  if (returnValue == zc::none) { return zc::none; }
  ZC_IF_SOME(value, returnValue) {
    if (value.kind() == mir::MirOperandKind::Constant || value.place().local() != local.id ||
        value.place().projections().size() != 0) {
      return zc::none;
    }
  }

  // Every element must be a constant of an integer carrier; lower each to a slot
  // in MIR element order. That order is the source struct-literal property order
  // (the checker records aggregate elements by source index and the HIR and MIR
  // builders copy it unchanged); it is NOT the nominal type's declared field
  // order, which is destroyed by the digest sort in the signature facts, and it
  // makes no claim about the target ABI struct layout.
  if (aggregate.elements.size() == 0) { return zc::none; }
  // Defense in depth: a repeated property name is a checker error and must not
  // reach lowering with two slots for one field.
  zc::HashSet<identity::DefId> fields;
  fields.reserve(aggregate.elements.size());
  for (const auto& element : aggregate.elements) {
    if (fields.contains(element.field)) { return zc::none; }
    fields.insert(element.field);
  }
  zc::Vector<IntegerConstant> slots(aggregate.elements.size());
  for (const auto& element : aggregate.elements) {
    if (element.operand.kind() != mir::MirOperandKind::Constant) { return zc::none; }
    const auto& constant = element.operand.constantValue();
    auto carrier = integerCarrierFor(constant.type, semanticTypes);
    if (carrier == zc::none) { return zc::none; }
    const auto carrierValue = ZC_REQUIRE_NONNULL(carrier);
    const auto integer = constant.value.integerValue();
    if (integer == zc::none) { return zc::none; }
    auto bits = zeroExtendedBits(ZC_REQUIRE_NONNULL(integer), carrierValue.integerWidth());
    if (bits == zc::none) { return zc::none; }
    auto slot = IntegerConstant::from(carrierValue, ZC_REQUIRE_NONNULL(bits));
    if (slot == zc::none) { return zc::none; }
    slots.add(ZC_REQUIRE_NONNULL(slot));
  }

  // The function return carrier is the first slot's carrier as a transitional
  // placeholder; the translator derives the real literal-struct return type from
  // the slot carriers, so this only satisfies the integer entry check.
  const auto placeholderCarrier = slots[0].carrier();

  auto terminator = Terminator::returnAggregate(zc::mv(slots));
  if (terminator == zc::none) { return zc::none; }

  auto entryId = LirBlockId::fromOrdinal(1);
  if (entryId == zc::none) { return zc::none; }
  zc::Vector<BasicBlock> blocks;
  blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(entryId), ZC_REQUIRE_NONNULL(zc::mv(terminator))));

  zc::Vector<Function> functions;
  functions.add(Function(function.owner, zc::heapString("zom.module_init"), placeholderCarrier,
                         zc::mv(blocks)));
  return Module(zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerLocalFieldBinaryReturn(
    const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes) {
  AggregateTypeTable aggregateTypes;
  // Admit only the multi-field struct-local field-binary shape. We re-check
  // every structural fact here so lowering is total over its declared input
  // and fail-closed otherwise.
  if (function.kind != mir::MirFunctionKind::Function || function.sourceScopes.size() != 1 ||
      function.locals.size() != 4 || function.blocks.size() != 1) {
    return zc::none;
  }

  const auto& aggregateLocal = function.locals[0];
  const auto& leftLocal = function.locals[1];
  const auto& rightLocal = function.locals[2];
  const auto& resultLocal = function.locals[3];
  if (aggregateLocal.kind != mir::MirLocalKind::UserLocal ||
      leftLocal.kind != mir::MirLocalKind::Temporary ||
      rightLocal.kind != mir::MirLocalKind::Temporary ||
      resultLocal.kind != mir::MirLocalKind::Temporary || aggregateLocal.id.ordinal() != 1 ||
      leftLocal.id.ordinal() != 2 || rightLocal.id.ordinal() != 3 ||
      resultLocal.id.ordinal() != 4 || resultLocal.type != function.resultType) {
    return zc::none;
  }

  const auto& block = function.blocks[0];
  if (block.statements.size() != 8) { return zc::none; }
  if (block.statements[0].kind() != mir::MirStatementKind::StorageLive ||
      block.statements[0].storageLocal() != aggregateLocal.id ||
      block.statements[1].kind() != mir::MirStatementKind::Assign ||
      block.statements[2].kind() != mir::MirStatementKind::StorageLive ||
      block.statements[2].storageLocal() != leftLocal.id ||
      block.statements[3].kind() != mir::MirStatementKind::Assign ||
      block.statements[4].kind() != mir::MirStatementKind::StorageLive ||
      block.statements[4].storageLocal() != rightLocal.id ||
      block.statements[5].kind() != mir::MirStatementKind::Assign ||
      block.statements[6].kind() != mir::MirStatementKind::StorageLive ||
      block.statements[6].storageLocal() != resultLocal.id ||
      block.statements[7].kind() != mir::MirStatementKind::Assign) {
    return zc::none;
  }

  // The aggregate assignment constructs the struct local from constant
  // elements. Element order is the source struct-literal property order, so it
  // is also the carrier's field order and the extraction index space.
  const auto& aggregateAssignment = block.statements[1].assignmentValue();
  if (aggregateAssignment.destination.local() != aggregateLocal.id ||
      aggregateAssignment.destination.projections().size() != 0 ||
      aggregateAssignment.initialization != mir::MirInitializationKind::Initialize ||
      aggregateAssignment.value.kind() != mir::MirRvalueKind::NominalAggregate) {
    return zc::none;
  }
  const auto& aggregate = aggregateAssignment.value.nominalAggregateValue();
  if (aggregate.elements.size() == 0 || aggregate.type != aggregateLocal.type) { return zc::none; }
  zc::Vector<ValueType> elementCarriers;
  zc::Vector<Operand> elementOperands;
  for (const auto& element : aggregate.elements) {
    if (element.operand.kind() != mir::MirOperandKind::Constant) { return zc::none; }
    auto carrier = integerCarrierFor(element.operand.constantValue().type, semanticTypes);
    if (carrier == zc::none) { return zc::none; }
    const auto carrierValue = ZC_REQUIRE_NONNULL(carrier);
    auto lowered = lirOperandFor(element.operand, carrierValue);
    if (lowered == zc::none) { return zc::none; }
    elementCarriers.add(carrierValue);
    elementOperands.add(zc::mv(ZC_REQUIRE_NONNULL(lowered)));
  }
  auto aggregateCarrier =
      nominalAggregateCarrierFor(aggregateTypes, aggregate.type, semanticTypes, elementCarriers);
  if (aggregateCarrier == zc::none) { return zc::none; }
  const auto aggregateCarrierValue = ZC_REQUIRE_NONNULL(aggregateCarrier);
  auto aggregateConstant =
      AggregateConstant::from(aggregateTypes, aggregateCarrierValue, zc::mv(elementOperands));
  if (aggregateConstant == zc::none) { return zc::none; }

  // Both field extractions read the aggregate local at their source index.
  const auto leftCarrier = integerCarrierFor(leftLocal.type, semanticTypes);
  const auto rightCarrier = integerCarrierFor(rightLocal.type, semanticTypes);
  const auto resultCarrier = integerCarrierFor(resultLocal.type, semanticTypes);
  if (leftCarrier == zc::none || rightCarrier == zc::none || resultCarrier == zc::none) {
    return zc::none;
  }
  const auto leftCarrierValue = ZC_REQUIRE_NONNULL(leftCarrier);
  const auto rightCarrierValue = ZC_REQUIRE_NONNULL(rightCarrier);
  const auto resultCarrierValue = ZC_REQUIRE_NONNULL(resultCarrier);
  const auto aggregateFields = aggregateTypes.fields(aggregateCarrierValue);

  const auto& leftAssignment = block.statements[3].assignmentValue();
  const auto& rightAssignment = block.statements[5].assignmentValue();
  if (leftAssignment.destination.local() != leftLocal.id ||
      leftAssignment.destination.projections().size() != 0 ||
      leftAssignment.initialization != mir::MirInitializationKind::Initialize ||
      leftAssignment.value.kind() != mir::MirRvalueKind::ExtractField ||
      rightAssignment.destination.local() != rightLocal.id ||
      rightAssignment.destination.projections().size() != 0 ||
      rightAssignment.initialization != mir::MirInitializationKind::Initialize ||
      rightAssignment.value.kind() != mir::MirRvalueKind::ExtractField) {
    return zc::none;
  }
  const auto& leftExtract = leftAssignment.value.extractFieldValue();
  const auto& rightExtract = rightAssignment.value.extractFieldValue();
  const auto extractionMatches = [&](const mir::MirExtractFieldRvalue& extract,
                                     const mir::MirLocalDeclaration& target,
                                     ValueType targetCarrier) {
    return extract.source.kind() != mir::MirOperandKind::Constant &&
           extract.source.place().local() == aggregateLocal.id &&
           extract.source.place().projections().size() == 0 && extract.resultType == target.type &&
           extract.fieldIndex < aggregateFields.size() &&
           aggregateFields[extract.fieldIndex].type == targetCarrier;
  };
  if (!extractionMatches(leftExtract, leftLocal, leftCarrierValue) ||
      !extractionMatches(rightExtract, rightLocal, rightCarrierValue) ||
      leftExtract.fieldIndex == rightExtract.fieldIndex) {
    return zc::none;
  }

  // The binary combines the two extracted fields.
  const auto& resultAssignment = block.statements[7].assignmentValue();
  if (resultAssignment.destination.local() != resultLocal.id ||
      resultAssignment.destination.projections().size() != 0 ||
      resultAssignment.initialization != mir::MirInitializationKind::Initialize) {
    return zc::none;
  }
  zc::Vector<Statement> statements;
  statements.add(
      Statement::assign(aggregateLocal.id.ordinal(),
                        Operand::constant(zc::mv(ZC_REQUIRE_NONNULL(aggregateConstant)))));
  statements.add(Statement::extractField(leftLocal.id.ordinal(), aggregateLocal.id.ordinal(),
                                         leftExtract.fieldIndex));
  statements.add(Statement::extractField(rightLocal.id.ordinal(), aggregateLocal.id.ordinal(),
                                         rightExtract.fieldIndex));
  if (resultAssignment.value.kind() == mir::MirRvalueKind::Arithmetic) {
    const auto& arithmetic = resultAssignment.value.arithmeticValue();
    auto op = lirArithmeticOpFor(arithmetic, semanticTypes);
    if (op == zc::none || arithmetic.resultType != resultLocal.type) { return zc::none; }
    statements.add(Statement::arithmetic(resultLocal.id.ordinal(), ZC_REQUIRE_NONNULL(op),
                                         Operand::localUse(leftLocal.id.ordinal()),
                                         Operand::localUse(rightLocal.id.ordinal())));
  } else if (resultAssignment.value.kind() == mir::MirRvalueKind::Comparison) {
    const auto& comparison = resultAssignment.value.comparisonValue();
    auto op = lirComparisonOpFor(comparison, semanticTypes);
    if (comparison.resultType != resultLocal.type) { return zc::none; }
    statements.add(Statement::compare(resultLocal.id.ordinal(), op,
                                      Operand::localUse(leftLocal.id.ordinal()),
                                      Operand::localUse(rightLocal.id.ordinal())));
  } else {
    return zc::none;
  }

  if (block.terminator.kind() != mir::MirTerminatorKind::Return) { return zc::none; }
  const auto& returnValue = block.terminator.returnValue().value;
  if (returnValue == zc::none) { return zc::none; }
  ZC_IF_SOME(value, returnValue) {
    if (value.kind() == mir::MirOperandKind::Constant || value.place().local() != resultLocal.id ||
        value.place().projections().size() != 0) {
      return zc::none;
    }
  }

  zc::Vector<Local> locals;
  locals.add(Local(aggregateLocal.id.ordinal(), aggregateCarrierValue));
  locals.add(Local(leftLocal.id.ordinal(), leftCarrierValue));
  locals.add(Local(rightLocal.id.ordinal(), rightCarrierValue));
  locals.add(Local(resultLocal.id.ordinal(), resultCarrierValue));

  auto entryId = LirBlockId::fromOrdinal(1);
  if (entryId == zc::none) { return zc::none; }
  zc::Vector<BasicBlock> blocks;
  blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(entryId), zc::mv(statements),
                        Terminator::returnLocal(resultLocal.id.ordinal())));

  zc::Vector<Function> functions;
  zc::Vector<Local> parameters;
  functions.add(Function(function.owner, moduleEntrySymbol(0), resultCarrierValue,
                         zc::mv(parameters), zc::mv(locals), zc::mv(blocks)));
  return Module(zc::mv(aggregateTypes), zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerConditionalReturn(
    const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes) {
  AggregateTypeTable aggregateTypes;
  // Admit only the verified four-block boolean-conditional return shape. We
  // re-check the structure here so lowering is total over its declared input
  // and fail-closed on anything else. The function has N parameters (a
  // boolean discriminant plus optional
  // integer value parameters an arm may return) and one result local.
  if (function.kind != mir::MirFunctionKind::Function || function.sourceScopes.size() != 1 ||
      function.locals.size() < 2 || function.blocks.size() != 4) {
    return zc::none;
  }

  const size_t parameterCount = function.locals.size() - 1;
  const auto& result = function.locals[parameterCount];
  if (result.kind != mir::MirLocalKind::FunctionResult || result.type != function.resultType) {
    return zc::none;
  }
  for (size_t i = 0; i < parameterCount; ++i) {
    if (function.locals[i].kind != mir::MirLocalKind::Parameter) { return zc::none; }
  }

  auto resultCarrier = integerCarrierFor(function.resultType, semanticTypes);
  if (resultCarrier == zc::none) { return zc::none; }
  const auto resultCarrierValue = ZC_REQUIRE_NONNULL(resultCarrier);

  const uint32_t resultOrdinal = result.id.ordinal();

  const auto& entry = function.blocks[0];
  const mir::MirBasicBlock* thenBlock = nullptr;
  const mir::MirBasicBlock* elseBlock = nullptr;
  const mir::MirBasicBlock* joinBlock = nullptr;
  if (!mir::resolveDiamondCfg(function, thenBlock, elseBlock, joinBlock)) { return zc::none; }

  // Entry: StorageLive(result); SwitchInt(bool cond param) -> then/else.
  if (entry.statements.size() != 1 ||
      entry.statements[0].kind() != mir::MirStatementKind::StorageLive ||
      entry.statements[0].storageLocal() != result.id ||
      entry.terminator.kind() != mir::MirTerminatorKind::SwitchInt) {
    return zc::none;
  }
  const auto& switchInt = entry.terminator.switchIntValue();
  if (switchInt.discriminant.kind() != mir::MirOperandKind::Copy ||
      switchInt.discriminant.place().projections().size() != 0 || switchInt.arms.size() != 2) {
    return zc::none;
  }
  // The discriminant is one of the boolean parameters; find it and check carrier.
  const uint32_t conditionOrdinal = switchInt.discriminant.place().local().ordinal();
  bool conditionIsParameter = false;
  for (size_t i = 0; i < parameterCount; ++i) {
    if (function.locals[i].id == switchInt.discriminant.place().local()) {
      conditionIsParameter = true;
      if (boolCarrierFor(function.locals[i].type, semanticTypes) == zc::none) { return zc::none; }
    }
  }
  if (!conditionIsParameter) { return zc::none; }
  // The true arm targets the then block; the false arm and default target the
  // else block, matching the verified diamond.
  const auto trueTargetOrdinal = switchInt.arms[0].target.ordinal();
  const auto falseTargetOrdinal = switchInt.arms[1].target.ordinal();
  if (trueTargetOrdinal != thenBlock->id.ordinal() ||
      falseTargetOrdinal != elseBlock->id.ordinal() || switchInt.defaultTarget != elseBlock->id) {
    return zc::none;
  }

  // Lowers one arm-binary operand: an integer constant or a parameter
  // place-use. Both operands of an arm binary share the integer carrier.
  auto lowerArmBinaryOperand = [&](const mir::MirOperand& operand) -> zc::Maybe<Operand> {
    if (operand.kind() == mir::MirOperandKind::Constant) {
      auto carrier = integerCarrierFor(operand.constantValue().type, semanticTypes);
      if (carrier == zc::none) { return zc::none; }
      return lirOperandFor(operand, ZC_REQUIRE_NONNULL(carrier));
    }
    if (operand.place().projections().size() != 0) { return zc::none; }
    auto carrier = integerCarrierFor(operand.place().rootType(), semanticTypes);
    if (carrier == zc::none) { return zc::none; }
    return lirOperandFor(operand, ZC_REQUIRE_NONNULL(carrier));
  };

  // Each arm assigns the result local (a constant, a parameter place-use, or a
  // binary operation) then jumps to the join.
  auto lowerArm = [&](const mir::MirBasicBlock& branch, zc::Vector<Statement>& out) -> bool {
    if (branch.statements.size() != 1 ||
        branch.statements[0].kind() != mir::MirStatementKind::Assign ||
        branch.terminator.kind() != mir::MirTerminatorKind::Goto ||
        branch.terminator.gotoValue().target != joinBlock->id) {
      return false;
    }
    const auto& assignment = branch.statements[0].assignmentValue();
    if (assignment.destination.local() != result.id ||
        assignment.destination.projections().size() != 0) {
      return false;
    }
    if (assignment.value.kind() == mir::MirRvalueKind::Use) {
      const auto& operand = assignment.value.useValue().operand;
      if (operand.kind() == mir::MirOperandKind::Constant &&
          operand.constantValue().type != function.resultType) {
        return false;
      }
      // A parameter place-use arm must reference an integer parameter of the
      // result type (a projected place is out of the slice).
      if (operand.kind() != mir::MirOperandKind::Constant &&
          (operand.place().projections().size() != 0 ||
           operand.place().rootType() != function.resultType)) {
        return false;
      }
      auto lowered = lirOperandFor(operand, resultCarrierValue);
      if (lowered == zc::none) { return false; }
      out.add(Statement::assign(resultOrdinal, zc::mv(ZC_REQUIRE_NONNULL(lowered))));
      return true;
    }
    if (assignment.value.kind() == mir::MirRvalueKind::Arithmetic) {
      const auto& arithmetic = assignment.value.arithmeticValue();
      auto op = lirArithmeticOpFor(arithmetic, semanticTypes);
      if (op == zc::none || arithmetic.resultType != function.resultType) { return false; }
      auto left = lowerArmBinaryOperand(arithmetic.left);
      auto right = lowerArmBinaryOperand(arithmetic.right);
      if (left == zc::none || right == zc::none) { return false; }
      out.add(Statement::arithmetic(resultOrdinal, ZC_REQUIRE_NONNULL(op),
                                    zc::mv(ZC_REQUIRE_NONNULL(left)),
                                    zc::mv(ZC_REQUIRE_NONNULL(right))));
      return true;
    }
    if (assignment.value.kind() == mir::MirRvalueKind::Comparison) {
      const auto& comparison = assignment.value.comparisonValue();
      if (comparison.resultType != function.resultType) { return false; }
      auto left = lowerArmBinaryOperand(comparison.left);
      auto right = lowerArmBinaryOperand(comparison.right);
      if (left == zc::none || right == zc::none) { return false; }
      out.add(Statement::compare(resultOrdinal, lirComparisonOpFor(comparison, semanticTypes),
                                 zc::mv(ZC_REQUIRE_NONNULL(left)),
                                 zc::mv(ZC_REQUIRE_NONNULL(right))));
      return true;
    }
    if (assignment.value.kind() == mir::MirRvalueKind::ExtractField) {
      // Enum tuple-variant destructure: extract the payload at the positional
      // field index from the aggregate-typed scrutinee parameter.
      const auto& extract = assignment.value.extractFieldValue();
      if (extract.resultType != function.resultType) { return false; }
      if (extract.source.kind() == mir::MirOperandKind::Constant ||
          extract.source.place().projections().size() != 0) {
        return false;
      }
      const uint32_t sourceOrdinal = extract.source.place().local().ordinal();
      out.add(Statement::extractField(resultOrdinal, sourceOrdinal, extract.fieldIndex));
      return true;
    }
    return false;
  };

  zc::Vector<Statement> thenStatements;
  zc::Vector<Statement> elseStatements;
  if (!lowerArm(*thenBlock, thenStatements) || !lowerArm(*elseBlock, elseStatements)) {
    return zc::none;
  }

  // Join: no statements; Return(place-use result).
  if (joinBlock->statements.size() != 0 ||
      joinBlock->terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& returnValue = joinBlock->terminator.returnValue().value;
  if (returnValue == zc::none) { return zc::none; }
  bool returnsResult = false;
  ZC_IF_SOME(value, returnValue) {
    returnsResult = value.kind() != mir::MirOperandKind::Constant &&
                    value.place().local() == result.id && value.place().projections().size() == 0;
  }
  if (!returnsResult) { return zc::none; }

  // Build the four LIR blocks.
  auto entryId = LirBlockId::fromOrdinal(1);
  auto thenId = LirBlockId::fromOrdinal(2);
  auto elseId = LirBlockId::fromOrdinal(3);
  auto joinId = LirBlockId::fromOrdinal(4);
  if (entryId == zc::none || thenId == zc::none || elseId == zc::none || joinId == zc::none) {
    return zc::none;
  }

  zc::Vector<BasicBlock> blocks;
  {
    zc::Vector<Statement> none;
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(entryId), zc::mv(none),
                          Terminator::condBranch(conditionOrdinal, ZC_REQUIRE_NONNULL(thenId),
                                                 ZC_REQUIRE_NONNULL(elseId))));
  }
  blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(thenId), zc::mv(thenStatements),
                        Terminator::gotoBlock(ZC_REQUIRE_NONNULL(joinId))));
  blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(elseId), zc::mv(elseStatements),
                        Terminator::gotoBlock(ZC_REQUIRE_NONNULL(joinId))));
  {
    zc::Vector<Statement> none;
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(joinId), zc::mv(none),
                          Terminator::returnLocal(resultOrdinal)));
  }

  // Declare every parameter local: the boolean discriminant as its i1 carrier,
  // integer value parameters as their integer carriers, and tuple-variant enum
  // parameters as their aggregate (tag + payload) carriers.
  zc::Vector<Local> parameters;
  for (size_t i = 0; i < parameterCount; ++i) {
    const auto& parameterLocal = function.locals[i];
    zc::Maybe<ValueType> carrier = boolCarrierFor(parameterLocal.type, semanticTypes);
    if (carrier == zc::none) { carrier = integerCarrierFor(parameterLocal.type, semanticTypes); }
    if (carrier == zc::none) {
      carrier = enumAggregateCarrierFor(aggregateTypes, parameterLocal.type, semanticTypes,
                                        function.resultType);
    }
    if (carrier == zc::none) { return zc::none; }
    parameters.add(Local(parameterLocal.id.ordinal(), ZC_REQUIRE_NONNULL(carrier)));
  }
  zc::Vector<Local> locals;
  locals.add(Local(resultOrdinal, resultCarrierValue));

  zc::Vector<Function> functions;
  functions.add(Function(function.owner, zc::heapString("zom.conditional"), resultCarrierValue,
                         zc::mv(parameters), zc::mv(locals), zc::mv(blocks)));
  return Module(zc::mv(aggregateTypes), zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerLoopBodyReturn(
    const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes) {
  // Admit only the verified reducible four-block while-loop body return shape,
  // re-checking the structure here: a parameter-local prefix, one integer user
  // local brought to life by
  // StorageLive plus an initializing Assign of a constant, then a four-block
  // loop whose body overwrites the local and whose exit returns it. A trailing
  // break sends the body to the exit; a trailing continue or a write-only body
  // jumps back to the header.
  if (function.kind != mir::MirFunctionKind::Function || function.sourceScopes.size() != 1 ||
      function.blocks.size() != 4 || function.locals.size() < 2) {
    return zc::none;
  }

  size_t parameterCount = 0;
  while (parameterCount < function.locals.size() &&
         function.locals[parameterCount].kind == mir::MirLocalKind::Parameter) {
    ++parameterCount;
  }
  if (function.locals.size() - parameterCount != 1) { return zc::none; }
  const auto& localDecl = function.locals[parameterCount];
  if (localDecl.kind != mir::MirLocalKind::UserLocal) { return zc::none; }

  auto resultCarrier = integerCarrierFor(function.resultType, semanticTypes);
  if (resultCarrier == zc::none) { return zc::none; }
  const auto resultCarrierValue = ZC_REQUIRE_NONNULL(resultCarrier);
  if (resultCarrierValue.kind() != ValueTypeKind::Integer) { return zc::none; }

  const auto& entry = function.blocks[0];
  const mir::MirBasicBlock* header = nullptr;
  const mir::MirBasicBlock* body = nullptr;
  const mir::MirBasicBlock* exit = nullptr;
  if (!mir::resolveLoopCfg(function, header, body, exit)) { return zc::none; }

  // Entry: StorageLive(local); Assign(local = constant, Initialize); Goto(header).
  if (entry.statements.size() != 2 ||
      entry.statements[0].kind() != mir::MirStatementKind::StorageLive ||
      entry.statements[0].storageLocal() != localDecl.id ||
      entry.statements[1].kind() != mir::MirStatementKind::Assign ||
      entry.terminator.kind() != mir::MirTerminatorKind::Goto ||
      entry.terminator.gotoValue().target != header->id) {
    return zc::none;
  }
  const auto& initAssign = entry.statements[1].assignmentValue();
  if (initAssign.destination.local() != localDecl.id ||
      initAssign.destination.projections().size() != 0 ||
      initAssign.initialization != mir::MirInitializationKind::Initialize ||
      initAssign.value.kind() != mir::MirRvalueKind::Use) {
    return zc::none;
  }
  const auto& initOperand = initAssign.value.useValue().operand;
  if (initOperand.kind() != mir::MirOperandKind::Constant ||
      initOperand.constantValue().type != localDecl.type) {
    return zc::none;
  }
  auto initLowered = lirOperandFor(initOperand, resultCarrierValue);
  if (initLowered == zc::none) { return zc::none; }

  // Header: no statements; SwitchInt(bool param) [true -> body], default = exit.
  if (header->statements.size() != 0 ||
      header->terminator.kind() != mir::MirTerminatorKind::SwitchInt) {
    return zc::none;
  }
  const auto& switchInt = header->terminator.switchIntValue();
  if (switchInt.discriminant.kind() != mir::MirOperandKind::Copy ||
      switchInt.discriminant.place().projections().size() != 0 || switchInt.arms.size() != 1 ||
      switchInt.arms[0].target != body->id || switchInt.defaultTarget != exit->id) {
    return zc::none;
  }
  const auto conditionLocalId = switchInt.discriminant.place().local();

  // Identify the condition parameter and verify every carrier: the condition
  // is Bit1, every other parameter and the user local share the result carrier.
  uint32_t conditionOrdinal = 0;
  bool conditionFound = false;
  for (size_t i = 0; i < parameterCount; ++i) {
    const auto& param = function.locals[i];
    if (param.id == conditionLocalId) {
      auto boolCarrier = boolCarrierFor(param.type, semanticTypes);
      if (boolCarrier == zc::none) { return zc::none; }
      conditionOrdinal = param.id.ordinal();
      conditionFound = true;
    } else {
      auto carrier = integerCarrierFor(param.type, semanticTypes);
      if (carrier == zc::none || ZC_REQUIRE_NONNULL(carrier) != resultCarrierValue) {
        return zc::none;
      }
    }
  }
  if (!conditionFound) { return zc::none; }
  {
    auto carrier = integerCarrierFor(localDecl.type, semanticTypes);
    if (carrier == zc::none || ZC_REQUIRE_NONNULL(carrier) != resultCarrierValue) {
      return zc::none;
    }
  }

  // Body: one or more Overwrite assigns of the local, then Goto(exit) for a
  // trailing break or Goto(header) back-edge for continue/fallthrough.
  if (body->statements.size() < 1 || body->terminator.kind() != mir::MirTerminatorKind::Goto) {
    return zc::none;
  }
  const bool breaksToExit = body->terminator.gotoValue().target == exit->id;
  if (!breaksToExit && body->terminator.gotoValue().target != header->id) { return zc::none; }

  auto leafOperand = [&](const mir::MirOperand& operand) -> zc::Maybe<Operand> {
    if (operand.kind() == mir::MirOperandKind::Constant) {
      return lirOperandFor(operand, resultCarrierValue);
    }
    if (operand.place().projections().size() != 0) { return zc::none; }
    const uint32_t ordinal = operand.place().local().ordinal();
    bool declared = false;
    for (const auto& local : function.locals) {
      if (local.id.ordinal() == ordinal) {
        declared = true;
        break;
      }
    }
    if (!declared) { return zc::none; }
    return Operand::localUse(ordinal);
  };

  const uint32_t destinationOrdinal = localDecl.id.ordinal();
  zc::Vector<Statement> bodyStatements;
  for (const auto& statement : body->statements) {
    if (statement.kind() != mir::MirStatementKind::Assign) { return zc::none; }
    const auto& assignment = statement.assignmentValue();
    if (assignment.destination.local() != localDecl.id ||
        assignment.destination.projections().size() != 0 ||
        assignment.initialization != mir::MirInitializationKind::Overwrite) {
      return zc::none;
    }
    if (assignment.value.kind() == mir::MirRvalueKind::Use) {
      auto lowered = leafOperand(assignment.value.useValue().operand);
      if (lowered == zc::none) { return zc::none; }
      bodyStatements.add(
          Statement::assign(destinationOrdinal, zc::mv(ZC_REQUIRE_NONNULL(lowered))));
    } else if (assignment.value.kind() == mir::MirRvalueKind::Arithmetic) {
      const auto& arithmetic = assignment.value.arithmeticValue();
      auto op = lirArithmeticOpFor(arithmetic, semanticTypes);
      if (op == zc::none) { return zc::none; }
      if (arithmetic.resultType != localDecl.type) { return zc::none; }
      auto left = leafOperand(arithmetic.left);
      auto right = leafOperand(arithmetic.right);
      if (left == zc::none || right == zc::none) { return zc::none; }
      bodyStatements.add(Statement::arithmetic(destinationOrdinal, ZC_REQUIRE_NONNULL(op),
                                               zc::mv(ZC_REQUIRE_NONNULL(left)),
                                               zc::mv(ZC_REQUIRE_NONNULL(right))));
    } else if (assignment.value.kind() == mir::MirRvalueKind::Comparison) {
      const auto& comparison = assignment.value.comparisonValue();
      auto op = lirComparisonOpFor(comparison, semanticTypes);
      if (comparison.resultType != localDecl.type) { return zc::none; }
      auto left = leafOperand(comparison.left);
      auto right = leafOperand(comparison.right);
      if (left == zc::none || right == zc::none) { return zc::none; }
      bodyStatements.add(Statement::compare(destinationOrdinal, op,
                                            zc::mv(ZC_REQUIRE_NONNULL(left)),
                                            zc::mv(ZC_REQUIRE_NONNULL(right))));
    } else {
      return zc::none;
    }
  }

  // Exit: no statements; Return(place-use local).
  if (exit->statements.size() != 0 || exit->terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& returnValue = exit->terminator.returnValue().value;
  if (returnValue == zc::none) { return zc::none; }
  bool returnsLocal = false;
  ZC_IF_SOME(value, returnValue) {
    returnsLocal = value.kind() != mir::MirOperandKind::Constant &&
                   value.place().local() == localDecl.id && value.place().projections().size() == 0;
  }
  if (!returnsLocal) { return zc::none; }

  auto entryId = LirBlockId::fromOrdinal(1);
  auto headerId = LirBlockId::fromOrdinal(2);
  auto bodyId = LirBlockId::fromOrdinal(3);
  auto exitId = LirBlockId::fromOrdinal(4);
  if (entryId == zc::none || headerId == zc::none || bodyId == zc::none || exitId == zc::none) {
    return zc::none;
  }

  zc::Vector<BasicBlock> blocks;
  {
    zc::Vector<Statement> entryStatements;
    entryStatements.add(
        Statement::assign(destinationOrdinal, zc::mv(ZC_REQUIRE_NONNULL(initLowered))));
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(entryId), zc::mv(entryStatements),
                          Terminator::gotoBlock(ZC_REQUIRE_NONNULL(headerId))));
  }
  {
    zc::Vector<Statement> none;
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(headerId), zc::mv(none),
                          Terminator::condBranch(conditionOrdinal, ZC_REQUIRE_NONNULL(bodyId),
                                                 ZC_REQUIRE_NONNULL(exitId))));
  }
  {
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(bodyId), zc::mv(bodyStatements),
                          Terminator::gotoBlock(breaksToExit ? ZC_REQUIRE_NONNULL(exitId)
                                                             : ZC_REQUIRE_NONNULL(headerId))));
  }
  {
    zc::Vector<Statement> none;
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(exitId), zc::mv(none),
                          Terminator::returnLocal(destinationOrdinal)));
  }

  zc::Vector<Local> parameters;
  for (size_t i = 0; i < parameterCount; ++i) {
    const auto& param = function.locals[i];
    if (param.id == conditionLocalId) {
      auto carrier = boolCarrierFor(param.type, semanticTypes);
      parameters.add(Local(param.id.ordinal(), ZC_REQUIRE_NONNULL(carrier)));
    } else {
      parameters.add(Local(param.id.ordinal(), resultCarrierValue));
    }
  }
  zc::Vector<Local> locals;
  locals.add(Local(destinationOrdinal, resultCarrierValue));

  // A parameter-free loop body folds to the reserved no-argument
  // `zom.module_init` entry the runtime `_start` calls; a parameterized body
  // keeps an index-independent reserved symbol and stays object-only.
  zc::String symbol = zc::heapString(parameterCount == 0 ? "zom.module_init" : "zom.loop_body");
  zc::Vector<Function> functions;
  functions.add(Function(function.owner, zc::mv(symbol), resultCarrierValue, zc::mv(parameters),
                         zc::mv(locals), zc::mv(blocks)));
  return Module(zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerDoWhileLoopBodyReturn(
    const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes) {
  // Admit only the verified reducible four-block do-while loop-body return
  // shape, re-checking the structure here: a parameter-local prefix, one
  // integer user local (the accumulator) brought to life by
  // StorageLive plus an initializing Assign of a constant, and a boolean
  // temporary (the comparison result); a four-block body-before-condition
  // loop whose body overwrites the local, whose condition block evaluates
  // the comparison into the temp and switches on it, and whose exit returns
  // the local. A trailing break sends the body to the exit; a trailing
  // continue or a write-only body jumps to the condition block.
  if (function.kind != mir::MirFunctionKind::Function || function.sourceScopes.size() != 1 ||
      function.blocks.size() != 4 || function.locals.size() < 2) {
    return zc::none;
  }

  size_t parameterCount = 0;
  while (parameterCount < function.locals.size() &&
         function.locals[parameterCount].kind == mir::MirLocalKind::Parameter) {
    ++parameterCount;
  }
  if (function.locals.size() - parameterCount != 2) { return zc::none; }
  const auto& localDecl = function.locals[parameterCount];
  const auto& tempDecl = function.locals[parameterCount + 1];
  if (localDecl.kind != mir::MirLocalKind::UserLocal ||
      tempDecl.kind != mir::MirLocalKind::Temporary) {
    return zc::none;
  }

  auto resultCarrier = integerCarrierFor(function.resultType, semanticTypes);
  if (resultCarrier == zc::none) { return zc::none; }
  const auto resultCarrierValue = ZC_REQUIRE_NONNULL(resultCarrier);
  if (resultCarrierValue.kind() != ValueTypeKind::Integer) { return zc::none; }
  auto tempCarrier = boolCarrierFor(tempDecl.type, semanticTypes);
  if (tempCarrier == zc::none) { return zc::none; }
  const auto tempCarrierValue = ZC_REQUIRE_NONNULL(tempCarrier);
  {
    auto carrier = integerCarrierFor(localDecl.type, semanticTypes);
    if (carrier == zc::none || ZC_REQUIRE_NONNULL(carrier) != resultCarrierValue) {
      return zc::none;
    }
  }
  for (size_t i = 0; i < parameterCount; ++i) {
    auto carrier = integerCarrierFor(function.locals[i].type, semanticTypes);
    if (carrier == zc::none || ZC_REQUIRE_NONNULL(carrier) != resultCarrierValue) {
      return zc::none;
    }
  }

  const auto& entry = function.blocks[0];
  if (entry.terminator.kind() != mir::MirTerminatorKind::Goto) { return zc::none; }
  // Resolve the do-while CFG structurally via Goto and SwitchInt edges. The
  // body Goto target is either the condition block (continue/fallthrough) or
  // the exit (trailing break); the condition block holds SwitchInt and the
  // exit holds Return.
  const auto* body = mir::findBlockById(function, entry.terminator.gotoValue().target);
  if (body == nullptr || body == &entry) { return zc::none; }
  if (body->terminator.kind() != mir::MirTerminatorKind::Goto) { return zc::none; }
  const auto* bodyTargetBlock = mir::findBlockById(function, body->terminator.gotoValue().target);
  if (bodyTargetBlock == nullptr || bodyTargetBlock == &entry || bodyTargetBlock == body) {
    return zc::none;
  }
  const mir::MirBasicBlock* condition = nullptr;
  const mir::MirBasicBlock* exit = nullptr;
  if (bodyTargetBlock->terminator.kind() == mir::MirTerminatorKind::SwitchInt) {
    condition = bodyTargetBlock;
    exit = mir::findBlockById(function, condition->terminator.switchIntValue().defaultTarget);
  } else if (bodyTargetBlock->terminator.kind() == mir::MirTerminatorKind::Return) {
    exit = bodyTargetBlock;
    // The condition block is the remaining block (entry, body, exit, condition).
    for (const auto& candidate : function.blocks) {
      if (&candidate != &entry && &candidate != body && &candidate != exit) {
        condition = &candidate;
        break;
      }
    }
  }
  if (condition == nullptr || exit == nullptr || condition == exit ||
      condition->terminator.kind() != mir::MirTerminatorKind::SwitchInt) {
    return zc::none;
  }

  // Entry: StorageLive(local); StorageLive(temp); Assign(local = constant,
  // Initialize); Goto(body).
  if (entry.statements.size() != 3 ||
      entry.statements[0].kind() != mir::MirStatementKind::StorageLive ||
      entry.statements[0].storageLocal() != localDecl.id ||
      entry.statements[1].kind() != mir::MirStatementKind::StorageLive ||
      entry.statements[1].storageLocal() != tempDecl.id ||
      entry.statements[2].kind() != mir::MirStatementKind::Assign ||
      entry.terminator.kind() != mir::MirTerminatorKind::Goto ||
      entry.terminator.gotoValue().target != body->id) {
    return zc::none;
  }
  const auto& initAssign = entry.statements[2].assignmentValue();
  if (initAssign.destination.local() != localDecl.id ||
      initAssign.destination.projections().size() != 0 ||
      initAssign.initialization != mir::MirInitializationKind::Initialize ||
      initAssign.value.kind() != mir::MirRvalueKind::Use) {
    return zc::none;
  }
  const auto& initOperand = initAssign.value.useValue().operand;
  if (initOperand.kind() != mir::MirOperandKind::Constant ||
      initOperand.constantValue().type != localDecl.type) {
    return zc::none;
  }
  auto initLowered = lirOperandFor(initOperand, resultCarrierValue);
  if (initLowered == zc::none) { return zc::none; }

  // Body: one or more Overwrite assigns of the local, then Goto(condition)
  // for continue/fallthrough or Goto(exit) for a trailing break.
  if (body->statements.size() < 1 || body->terminator.kind() != mir::MirTerminatorKind::Goto) {
    return zc::none;
  }
  const bool breaksToExit = body->terminator.gotoValue().target == exit->id;
  if (!breaksToExit && body->terminator.gotoValue().target != condition->id) { return zc::none; }

  auto leafOperand = [&](const mir::MirOperand& operand) -> zc::Maybe<Operand> {
    if (operand.kind() == mir::MirOperandKind::Constant) {
      return lirOperandFor(operand, resultCarrierValue);
    }
    if (operand.place().projections().size() != 0) { return zc::none; }
    const uint32_t ordinal = operand.place().local().ordinal();
    bool declared = false;
    for (const auto& local : function.locals) {
      if (local.id.ordinal() == ordinal) {
        declared = true;
        break;
      }
    }
    if (!declared) { return zc::none; }
    return Operand::localUse(ordinal);
  };

  const uint32_t destinationOrdinal = localDecl.id.ordinal();
  zc::Vector<Statement> bodyStatements;
  for (const auto& statement : body->statements) {
    if (statement.kind() != mir::MirStatementKind::Assign) { return zc::none; }
    const auto& assignment = statement.assignmentValue();
    if (assignment.destination.local() != localDecl.id ||
        assignment.destination.projections().size() != 0 ||
        assignment.initialization != mir::MirInitializationKind::Overwrite) {
      return zc::none;
    }
    if (assignment.value.kind() == mir::MirRvalueKind::Use) {
      auto lowered = leafOperand(assignment.value.useValue().operand);
      if (lowered == zc::none) { return zc::none; }
      bodyStatements.add(
          Statement::assign(destinationOrdinal, zc::mv(ZC_REQUIRE_NONNULL(lowered))));
    } else if (assignment.value.kind() == mir::MirRvalueKind::Arithmetic) {
      const auto& arithmetic = assignment.value.arithmeticValue();
      auto op = lirArithmeticOpFor(arithmetic, semanticTypes);
      if (op == zc::none) { return zc::none; }
      if (arithmetic.resultType != localDecl.type) { return zc::none; }
      auto left = leafOperand(arithmetic.left);
      auto right = leafOperand(arithmetic.right);
      if (left == zc::none || right == zc::none) { return zc::none; }
      bodyStatements.add(Statement::arithmetic(destinationOrdinal, ZC_REQUIRE_NONNULL(op),
                                               zc::mv(ZC_REQUIRE_NONNULL(left)),
                                               zc::mv(ZC_REQUIRE_NONNULL(right))));
    } else if (assignment.value.kind() == mir::MirRvalueKind::Comparison) {
      const auto& comparison = assignment.value.comparisonValue();
      auto op = lirComparisonOpFor(comparison, semanticTypes);
      if (comparison.resultType != localDecl.type) { return zc::none; }
      auto left = leafOperand(comparison.left);
      auto right = leafOperand(comparison.right);
      if (left == zc::none || right == zc::none) { return zc::none; }
      bodyStatements.add(Statement::compare(destinationOrdinal, op,
                                            zc::mv(ZC_REQUIRE_NONNULL(left)),
                                            zc::mv(ZC_REQUIRE_NONNULL(right))));
    } else {
      return zc::none;
    }
  }

  // Condition: Assign(temp = Comparison(op, copy(local), constant),
  // Initialize); SwitchInt(copy(temp)) [true -> body], default = exit.
  if (condition->statements.size() != 1 ||
      condition->statements[0].kind() != mir::MirStatementKind::Assign ||
      condition->terminator.kind() != mir::MirTerminatorKind::SwitchInt) {
    return zc::none;
  }
  const auto& condAssign = condition->statements[0].assignmentValue();
  if (condAssign.destination.local() != tempDecl.id ||
      condAssign.destination.projections().size() != 0 ||
      condAssign.initialization != mir::MirInitializationKind::Overwrite ||
      condAssign.value.kind() != mir::MirRvalueKind::Comparison) {
    return zc::none;
  }
  const auto& comparison = condAssign.value.comparisonValue();
  auto cmpOp = lirComparisonOpFor(comparison, semanticTypes);
  if (comparison.resultType != tempDecl.type) { return zc::none; }
  if (comparison.left.kind() != mir::MirOperandKind::Copy ||
      comparison.left.place().local() != localDecl.id ||
      comparison.left.place().projections().size() != 0) {
    return zc::none;
  }
  if (comparison.right.kind() != mir::MirOperandKind::Constant ||
      comparison.right.constantValue().type != localDecl.type) {
    return zc::none;
  }
  auto condRightLowered = lirOperandFor(comparison.right, resultCarrierValue);
  if (condRightLowered == zc::none) { return zc::none; }
  const auto& switchInt = condition->terminator.switchIntValue();
  if (switchInt.discriminant.kind() != mir::MirOperandKind::Copy ||
      switchInt.discriminant.place().local() != tempDecl.id ||
      switchInt.discriminant.place().projections().size() != 0 || switchInt.arms.size() != 1 ||
      switchInt.arms[0].target != body->id || switchInt.defaultTarget != exit->id) {
    return zc::none;
  }

  // Exit: no statements; Return(place-use local).
  if (exit->statements.size() != 0 || exit->terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& returnValue = exit->terminator.returnValue().value;
  if (returnValue == zc::none) { return zc::none; }
  bool returnsLocal = false;
  ZC_IF_SOME(value, returnValue) {
    returnsLocal = value.kind() != mir::MirOperandKind::Constant &&
                   value.place().local() == localDecl.id && value.place().projections().size() == 0;
  }
  if (!returnsLocal) { return zc::none; }

  const uint32_t tempOrdinal = tempDecl.id.ordinal();

  auto entryId = LirBlockId::fromOrdinal(1);
  auto bodyId = LirBlockId::fromOrdinal(2);
  auto conditionId = LirBlockId::fromOrdinal(3);
  auto exitId = LirBlockId::fromOrdinal(4);
  if (entryId == zc::none || bodyId == zc::none || conditionId == zc::none || exitId == zc::none) {
    return zc::none;
  }

  zc::Vector<BasicBlock> blocks;
  {
    zc::Vector<Statement> entryStatements;
    entryStatements.add(
        Statement::assign(destinationOrdinal, zc::mv(ZC_REQUIRE_NONNULL(initLowered))));
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(entryId), zc::mv(entryStatements),
                          Terminator::gotoBlock(ZC_REQUIRE_NONNULL(bodyId))));
  }
  {
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(bodyId), zc::mv(bodyStatements),
                          Terminator::gotoBlock(breaksToExit ? ZC_REQUIRE_NONNULL(exitId)
                                                             : ZC_REQUIRE_NONNULL(conditionId))));
  }
  {
    zc::Vector<Statement> conditionStatements;
    conditionStatements.add(Statement::compare(tempOrdinal, cmpOp,
                                               Operand::localUse(destinationOrdinal),
                                               zc::mv(ZC_REQUIRE_NONNULL(condRightLowered))));
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(conditionId), zc::mv(conditionStatements),
                          Terminator::condBranch(tempOrdinal, ZC_REQUIRE_NONNULL(bodyId),
                                                 ZC_REQUIRE_NONNULL(exitId))));
  }
  {
    zc::Vector<Statement> none;
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(exitId), zc::mv(none),
                          Terminator::returnLocal(destinationOrdinal)));
  }

  zc::Vector<Local> parameters;
  for (size_t i = 0; i < parameterCount; ++i) {
    parameters.add(Local(function.locals[i].id.ordinal(), resultCarrierValue));
  }
  zc::Vector<Local> locals;
  locals.add(Local(destinationOrdinal, resultCarrierValue));
  locals.add(Local(tempOrdinal, tempCarrierValue));

  // A parameter-free do-while body folds to the reserved no-argument
  // `zom.module_init` entry the runtime `_start` calls; a parameterized body
  // keeps an index-independent reserved symbol and stays object-only.
  zc::String symbol = zc::heapString(parameterCount == 0 ? "zom.module_init" : "zom.do_while_body");
  zc::Vector<Function> functions;
  functions.add(Function(function.owner, zc::mv(symbol), resultCarrierValue, zc::mv(parameters),
                         zc::mv(locals), zc::mv(blocks)));
  return Module(zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerWhileLoopBodyComparisonReturn(
    const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes) {
  // Admit only the verified reducible four-block while-loop comparison-condition
  // body return shape, re-checking the structure here: a parameter-local
  // prefix, one integer user local (the accumulator) brought
  // to life by StorageLive plus an initializing Assign of a constant, and a
  // boolean temporary (the comparison result); a four-block
  // condition-before-body loop whose condition block evaluates the comparison
  // into the temp and switches on it, whose body overwrites the local, and
  // whose exit returns the local. A trailing break sends the body to the
  // exit; a trailing continue or a write-only body jumps to the condition
  // block.
  if (function.kind != mir::MirFunctionKind::Function || function.sourceScopes.size() != 1 ||
      function.blocks.size() != 4 || function.locals.size() < 2) {
    return zc::none;
  }

  size_t parameterCount = 0;
  while (parameterCount < function.locals.size() &&
         function.locals[parameterCount].kind == mir::MirLocalKind::Parameter) {
    ++parameterCount;
  }
  if (function.locals.size() - parameterCount != 2) { return zc::none; }
  const auto& localDecl = function.locals[parameterCount];
  const auto& tempDecl = function.locals[parameterCount + 1];
  if (localDecl.kind != mir::MirLocalKind::UserLocal ||
      tempDecl.kind != mir::MirLocalKind::Temporary) {
    return zc::none;
  }

  auto resultCarrier = integerCarrierFor(function.resultType, semanticTypes);
  if (resultCarrier == zc::none) { return zc::none; }
  const auto resultCarrierValue = ZC_REQUIRE_NONNULL(resultCarrier);
  if (resultCarrierValue.kind() != ValueTypeKind::Integer) { return zc::none; }
  auto tempCarrier = boolCarrierFor(tempDecl.type, semanticTypes);
  if (tempCarrier == zc::none) { return zc::none; }
  const auto tempCarrierValue = ZC_REQUIRE_NONNULL(tempCarrier);
  {
    auto carrier = integerCarrierFor(localDecl.type, semanticTypes);
    if (carrier == zc::none || ZC_REQUIRE_NONNULL(carrier) != resultCarrierValue) {
      return zc::none;
    }
  }
  for (size_t i = 0; i < parameterCount; ++i) {
    auto carrier = integerCarrierFor(function.locals[i].type, semanticTypes);
    if (carrier == zc::none || ZC_REQUIRE_NONNULL(carrier) != resultCarrierValue) {
      return zc::none;
    }
  }

  const auto& entry = function.blocks[0];
  const mir::MirBasicBlock* condition = nullptr;
  const mir::MirBasicBlock* body = nullptr;
  const mir::MirBasicBlock* exit = nullptr;
  if (!mir::resolveLoopCfg(function, condition, body, exit)) { return zc::none; }

  // Entry: StorageLive(local); StorageLive(temp); Assign(local = constant,
  // Initialize); Goto(condition).
  if (entry.statements.size() != 3 ||
      entry.statements[0].kind() != mir::MirStatementKind::StorageLive ||
      entry.statements[0].storageLocal() != localDecl.id ||
      entry.statements[1].kind() != mir::MirStatementKind::StorageLive ||
      entry.statements[1].storageLocal() != tempDecl.id ||
      entry.statements[2].kind() != mir::MirStatementKind::Assign ||
      entry.terminator.kind() != mir::MirTerminatorKind::Goto ||
      entry.terminator.gotoValue().target != condition->id) {
    return zc::none;
  }
  const auto& initAssign = entry.statements[2].assignmentValue();
  if (initAssign.destination.local() != localDecl.id ||
      initAssign.destination.projections().size() != 0 ||
      initAssign.initialization != mir::MirInitializationKind::Initialize ||
      initAssign.value.kind() != mir::MirRvalueKind::Use) {
    return zc::none;
  }
  const auto& initOperand = initAssign.value.useValue().operand;
  if (initOperand.kind() != mir::MirOperandKind::Constant ||
      initOperand.constantValue().type != localDecl.type) {
    return zc::none;
  }
  auto initLowered = lirOperandFor(initOperand, resultCarrierValue);
  if (initLowered == zc::none) { return zc::none; }

  // Condition: Assign(temp = Comparison(op, copy(local), constant),
  // Overwrite); SwitchInt(copy(temp)) [true -> body], default = exit.
  if (condition->statements.size() != 1 ||
      condition->statements[0].kind() != mir::MirStatementKind::Assign ||
      condition->terminator.kind() != mir::MirTerminatorKind::SwitchInt) {
    return zc::none;
  }
  const auto& condAssign = condition->statements[0].assignmentValue();
  if (condAssign.destination.local() != tempDecl.id ||
      condAssign.destination.projections().size() != 0 ||
      condAssign.initialization != mir::MirInitializationKind::Overwrite ||
      condAssign.value.kind() != mir::MirRvalueKind::Comparison) {
    return zc::none;
  }
  const auto& comparison = condAssign.value.comparisonValue();
  auto cmpOp = lirComparisonOpFor(comparison, semanticTypes);
  if (comparison.resultType != tempDecl.type) { return zc::none; }
  if (comparison.left.kind() != mir::MirOperandKind::Copy ||
      comparison.left.place().local() != localDecl.id ||
      comparison.left.place().projections().size() != 0) {
    return zc::none;
  }
  if (comparison.right.kind() != mir::MirOperandKind::Constant ||
      comparison.right.constantValue().type != localDecl.type) {
    return zc::none;
  }
  auto condRightLowered = lirOperandFor(comparison.right, resultCarrierValue);
  if (condRightLowered == zc::none) { return zc::none; }
  const auto& switchInt = condition->terminator.switchIntValue();
  if (switchInt.discriminant.kind() != mir::MirOperandKind::Copy ||
      switchInt.discriminant.place().local() != tempDecl.id ||
      switchInt.discriminant.place().projections().size() != 0 || switchInt.arms.size() != 1 ||
      switchInt.arms[0].target != body->id || switchInt.defaultTarget != exit->id) {
    return zc::none;
  }

  // Body: one or more Overwrite assigns of the local, then Goto(condition)
  // for continue/fallthrough or Goto(exit) for a trailing break.
  if (body->statements.size() < 1 || body->terminator.kind() != mir::MirTerminatorKind::Goto) {
    return zc::none;
  }
  const bool breaksToExit = body->terminator.gotoValue().target == exit->id;
  if (!breaksToExit && body->terminator.gotoValue().target != condition->id) { return zc::none; }

  auto leafOperand = [&](const mir::MirOperand& operand) -> zc::Maybe<Operand> {
    if (operand.kind() == mir::MirOperandKind::Constant) {
      return lirOperandFor(operand, resultCarrierValue);
    }
    if (operand.place().projections().size() != 0) { return zc::none; }
    const uint32_t ordinal = operand.place().local().ordinal();
    bool declared = false;
    for (const auto& local : function.locals) {
      if (local.id.ordinal() == ordinal) {
        declared = true;
        break;
      }
    }
    if (!declared) { return zc::none; }
    return Operand::localUse(ordinal);
  };

  const uint32_t destinationOrdinal = localDecl.id.ordinal();
  zc::Vector<Statement> bodyStatements;
  for (const auto& statement : body->statements) {
    if (statement.kind() != mir::MirStatementKind::Assign) { return zc::none; }
    const auto& assignment = statement.assignmentValue();
    if (assignment.destination.local() != localDecl.id ||
        assignment.destination.projections().size() != 0 ||
        assignment.initialization != mir::MirInitializationKind::Overwrite) {
      return zc::none;
    }
    if (assignment.value.kind() == mir::MirRvalueKind::Use) {
      auto lowered = leafOperand(assignment.value.useValue().operand);
      if (lowered == zc::none) { return zc::none; }
      bodyStatements.add(
          Statement::assign(destinationOrdinal, zc::mv(ZC_REQUIRE_NONNULL(lowered))));
    } else if (assignment.value.kind() == mir::MirRvalueKind::Arithmetic) {
      const auto& arithmetic = assignment.value.arithmeticValue();
      auto op = lirArithmeticOpFor(arithmetic, semanticTypes);
      if (op == zc::none) { return zc::none; }
      if (arithmetic.resultType != localDecl.type) { return zc::none; }
      auto left = leafOperand(arithmetic.left);
      auto right = leafOperand(arithmetic.right);
      if (left == zc::none || right == zc::none) { return zc::none; }
      bodyStatements.add(Statement::arithmetic(destinationOrdinal, ZC_REQUIRE_NONNULL(op),
                                               zc::mv(ZC_REQUIRE_NONNULL(left)),
                                               zc::mv(ZC_REQUIRE_NONNULL(right))));
    } else if (assignment.value.kind() == mir::MirRvalueKind::Comparison) {
      const auto& comparison = assignment.value.comparisonValue();
      auto op = lirComparisonOpFor(comparison, semanticTypes);
      if (comparison.resultType != localDecl.type) { return zc::none; }
      auto left = leafOperand(comparison.left);
      auto right = leafOperand(comparison.right);
      if (left == zc::none || right == zc::none) { return zc::none; }
      bodyStatements.add(Statement::compare(destinationOrdinal, op,
                                            zc::mv(ZC_REQUIRE_NONNULL(left)),
                                            zc::mv(ZC_REQUIRE_NONNULL(right))));
    } else {
      return zc::none;
    }
  }

  // Exit: no statements; Return(place-use local).
  if (exit->statements.size() != 0 || exit->terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& returnValue = exit->terminator.returnValue().value;
  if (returnValue == zc::none) { return zc::none; }
  bool returnsLocal = false;
  ZC_IF_SOME(value, returnValue) {
    returnsLocal = value.kind() != mir::MirOperandKind::Constant &&
                   value.place().local() == localDecl.id && value.place().projections().size() == 0;
  }
  if (!returnsLocal) { return zc::none; }

  const uint32_t tempOrdinal = tempDecl.id.ordinal();

  auto entryId = LirBlockId::fromOrdinal(1);
  auto conditionId = LirBlockId::fromOrdinal(2);
  auto bodyId = LirBlockId::fromOrdinal(3);
  auto exitId = LirBlockId::fromOrdinal(4);
  if (entryId == zc::none || conditionId == zc::none || bodyId == zc::none || exitId == zc::none) {
    return zc::none;
  }

  zc::Vector<BasicBlock> blocks;
  {
    zc::Vector<Statement> entryStatements;
    entryStatements.add(
        Statement::assign(destinationOrdinal, zc::mv(ZC_REQUIRE_NONNULL(initLowered))));
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(entryId), zc::mv(entryStatements),
                          Terminator::gotoBlock(ZC_REQUIRE_NONNULL(conditionId))));
  }
  {
    zc::Vector<Statement> conditionStatements;
    conditionStatements.add(Statement::compare(tempOrdinal, cmpOp,
                                               Operand::localUse(destinationOrdinal),
                                               zc::mv(ZC_REQUIRE_NONNULL(condRightLowered))));
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(conditionId), zc::mv(conditionStatements),
                          Terminator::condBranch(tempOrdinal, ZC_REQUIRE_NONNULL(bodyId),
                                                 ZC_REQUIRE_NONNULL(exitId))));
  }
  {
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(bodyId), zc::mv(bodyStatements),
                          Terminator::gotoBlock(breaksToExit ? ZC_REQUIRE_NONNULL(exitId)
                                                             : ZC_REQUIRE_NONNULL(conditionId))));
  }
  {
    zc::Vector<Statement> none;
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(exitId), zc::mv(none),
                          Terminator::returnLocal(destinationOrdinal)));
  }

  zc::Vector<Local> parameters;
  for (size_t i = 0; i < parameterCount; ++i) {
    parameters.add(Local(function.locals[i].id.ordinal(), resultCarrierValue));
  }
  zc::Vector<Local> locals;
  locals.add(Local(destinationOrdinal, resultCarrierValue));
  locals.add(Local(tempOrdinal, tempCarrierValue));

  // A parameter-free while body folds to the reserved no-argument
  // `zom.module_init` entry the runtime `_start` calls; a parameterized body
  // keeps an index-independent reserved symbol and stays object-only.
  zc::String symbol = zc::heapString(parameterCount == 0 ? "zom.module_init" : "zom.while_body");
  zc::Vector<Function> functions;
  functions.add(Function(function.owner, zc::mv(symbol), resultCarrierValue, zc::mv(parameters),
                         zc::mv(locals), zc::mv(blocks)));
  return Module(zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerForLoopReturn(
    const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes) {
  // Admit only the verified reducible four-block for-loop return shape,
  // re-checking the structure here: a parameter-local prefix, one integer user
  // local (the loop variable)
  // brought to life by StorageLive plus an initializing Assign of a constant,
  // a boolean temporary (the comparison result), and an integer
  // function-result local; a four-block loop whose header computes the
  // comparison temp and switches on it, whose body overwrites the loop
  // variable with an arithmetic rvalue, and whose exit assigns the result a
  // constant and returns it.
  if (function.kind != mir::MirFunctionKind::Function || function.sourceScopes.size() != 1 ||
      function.blocks.size() != 4 || function.locals.size() < 3) {
    return zc::none;
  }

  size_t parameterCount = 0;
  while (parameterCount < function.locals.size() &&
         function.locals[parameterCount].kind == mir::MirLocalKind::Parameter) {
    ++parameterCount;
  }
  if (function.locals.size() - parameterCount != 3) { return zc::none; }
  const auto& localDecl = function.locals[parameterCount];
  const auto& tempDecl = function.locals[parameterCount + 1];
  const auto& resultDecl = function.locals[parameterCount + 2];
  if (localDecl.kind != mir::MirLocalKind::UserLocal ||
      tempDecl.kind != mir::MirLocalKind::Temporary ||
      resultDecl.kind != mir::MirLocalKind::FunctionResult ||
      resultDecl.type != function.resultType) {
    return zc::none;
  }

  auto resultCarrier = integerCarrierFor(function.resultType, semanticTypes);
  if (resultCarrier == zc::none) { return zc::none; }
  const auto resultCarrierValue = ZC_REQUIRE_NONNULL(resultCarrier);
  if (resultCarrierValue.kind() != ValueTypeKind::Integer) { return zc::none; }
  auto tempCarrier = boolCarrierFor(tempDecl.type, semanticTypes);
  if (tempCarrier == zc::none) { return zc::none; }
  const auto tempCarrierValue = ZC_REQUIRE_NONNULL(tempCarrier);
  {
    auto carrier = integerCarrierFor(localDecl.type, semanticTypes);
    if (carrier == zc::none || ZC_REQUIRE_NONNULL(carrier) != resultCarrierValue) {
      return zc::none;
    }
  }
  for (size_t i = 0; i < parameterCount; ++i) {
    auto carrier = integerCarrierFor(function.locals[i].type, semanticTypes);
    if (carrier == zc::none || ZC_REQUIRE_NONNULL(carrier) != resultCarrierValue) {
      return zc::none;
    }
  }

  const auto& entry = function.blocks[0];
  const mir::MirBasicBlock* header = nullptr;
  const mir::MirBasicBlock* body = nullptr;
  const mir::MirBasicBlock* exit = nullptr;
  if (!mir::resolveLoopCfg(function, header, body, exit)) { return zc::none; }

  // Entry: StorageLive(result); StorageLive(local); StorageLive(temp);
  // Assign(local = constant, Initialize);
  // Assign(temp = Comparison(op, copy(local), constant), Initialize);
  // Goto(header).
  if (entry.statements.size() != 5 ||
      entry.statements[0].kind() != mir::MirStatementKind::StorageLive ||
      entry.statements[0].storageLocal() != resultDecl.id ||
      entry.statements[1].kind() != mir::MirStatementKind::StorageLive ||
      entry.statements[1].storageLocal() != localDecl.id ||
      entry.statements[2].kind() != mir::MirStatementKind::StorageLive ||
      entry.statements[2].storageLocal() != tempDecl.id ||
      entry.statements[3].kind() != mir::MirStatementKind::Assign ||
      entry.statements[4].kind() != mir::MirStatementKind::Assign ||
      entry.terminator.kind() != mir::MirTerminatorKind::Goto ||
      entry.terminator.gotoValue().target != header->id) {
    return zc::none;
  }
  const auto& initAssign = entry.statements[3].assignmentValue();
  if (initAssign.destination.local() != localDecl.id ||
      initAssign.destination.projections().size() != 0 ||
      initAssign.initialization != mir::MirInitializationKind::Initialize ||
      initAssign.value.kind() != mir::MirRvalueKind::Use) {
    return zc::none;
  }
  const auto& initOperand = initAssign.value.useValue().operand;
  if (initOperand.kind() != mir::MirOperandKind::Constant ||
      initOperand.constantValue().type != localDecl.type) {
    return zc::none;
  }
  auto initLowered = lirOperandFor(initOperand, resultCarrierValue);
  if (initLowered == zc::none) { return zc::none; }
  // Entry condition comparison.
  const auto& entryCondAssign = entry.statements[4].assignmentValue();
  if (entryCondAssign.destination.local() != tempDecl.id ||
      entryCondAssign.destination.projections().size() != 0 ||
      entryCondAssign.initialization != mir::MirInitializationKind::Initialize ||
      entryCondAssign.value.kind() != mir::MirRvalueKind::Comparison) {
    return zc::none;
  }
  const auto& entryComparison = entryCondAssign.value.comparisonValue();
  auto cmpOp = lirComparisonOpFor(entryComparison, semanticTypes);
  if (entryComparison.resultType != tempDecl.type) { return zc::none; }
  if (entryComparison.left.kind() != mir::MirOperandKind::Copy ||
      entryComparison.left.place().local() != localDecl.id ||
      entryComparison.left.place().projections().size() != 0) {
    return zc::none;
  }
  if (entryComparison.right.kind() != mir::MirOperandKind::Constant ||
      entryComparison.right.constantValue().type != localDecl.type) {
    return zc::none;
  }
  auto condRightLowered = lirOperandFor(entryComparison.right, resultCarrierValue);
  if (condRightLowered == zc::none) { return zc::none; }

  // Header: SwitchInt(copy(temp)) [true -> body], default = exit.
  if (header->statements.size() != 0 ||
      header->terminator.kind() != mir::MirTerminatorKind::SwitchInt) {
    return zc::none;
  }
  const auto& switchInt = header->terminator.switchIntValue();
  if (switchInt.discriminant.kind() != mir::MirOperandKind::Copy ||
      switchInt.discriminant.place().local() != tempDecl.id ||
      switchInt.discriminant.place().projections().size() != 0 || switchInt.arms.size() != 1 ||
      switchInt.arms[0].target != body->id || switchInt.defaultTarget != exit->id) {
    return zc::none;
  }

  // Body: Assign(local = Arithmetic(op, copy(local), constant), Overwrite);
  // Assign(temp = Comparison(op, copy(local), constant), Overwrite);
  // Goto(exit) for a trailing break or Goto(header) back-edge for
  // continue/fallthrough.
  if (body->statements.size() != 2 || body->statements[0].kind() != mir::MirStatementKind::Assign ||
      body->statements[1].kind() != mir::MirStatementKind::Assign ||
      body->terminator.kind() != mir::MirTerminatorKind::Goto) {
    return zc::none;
  }
  const bool breaksToExit = body->terminator.gotoValue().target == exit->id;
  if (!breaksToExit && body->terminator.gotoValue().target != header->id) { return zc::none; }
  const auto& updateAssign = body->statements[0].assignmentValue();
  if (updateAssign.destination.local() != localDecl.id ||
      updateAssign.destination.projections().size() != 0 ||
      updateAssign.initialization != mir::MirInitializationKind::Overwrite ||
      updateAssign.value.kind() != mir::MirRvalueKind::Arithmetic) {
    return zc::none;
  }
  const auto& arithmetic = updateAssign.value.arithmeticValue();
  auto arithOp = lirArithmeticOpFor(arithmetic, semanticTypes);
  if (arithOp == zc::none) { return zc::none; }
  if (arithmetic.resultType != localDecl.type) { return zc::none; }
  if (arithmetic.left.kind() != mir::MirOperandKind::Copy ||
      arithmetic.left.place().local() != localDecl.id ||
      arithmetic.left.place().projections().size() != 0) {
    return zc::none;
  }
  if (arithmetic.right.kind() != mir::MirOperandKind::Constant ||
      arithmetic.right.constantValue().type != localDecl.type) {
    return zc::none;
  }
  auto arithRightLowered = lirOperandFor(arithmetic.right, resultCarrierValue);
  if (arithRightLowered == zc::none) { return zc::none; }
  // Body condition recompute.
  const auto& bodyCondAssign = body->statements[1].assignmentValue();
  if (bodyCondAssign.destination.local() != tempDecl.id ||
      bodyCondAssign.destination.projections().size() != 0 ||
      bodyCondAssign.initialization != mir::MirInitializationKind::Overwrite ||
      bodyCondAssign.value.kind() != mir::MirRvalueKind::Comparison) {
    return zc::none;
  }
  const auto& bodyComparison = bodyCondAssign.value.comparisonValue();
  if (bodyComparison.op != entryComparison.op || bodyComparison.resultType != tempDecl.type) {
    return zc::none;
  }
  if (bodyComparison.left.kind() != mir::MirOperandKind::Copy ||
      bodyComparison.left.place().local() != localDecl.id ||
      bodyComparison.left.place().projections().size() != 0) {
    return zc::none;
  }
  if (bodyComparison.right.kind() != mir::MirOperandKind::Constant ||
      bodyComparison.right.constantValue().type != localDecl.type) {
    return zc::none;
  }

  // Exit: Assign(result = constant, Initialize); Return(place-use result).
  if (exit->statements.size() != 1 || exit->statements[0].kind() != mir::MirStatementKind::Assign ||
      exit->terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& resultAssign = exit->statements[0].assignmentValue();
  if (resultAssign.destination.local() != resultDecl.id ||
      resultAssign.destination.projections().size() != 0 ||
      resultAssign.initialization != mir::MirInitializationKind::Initialize ||
      resultAssign.value.kind() != mir::MirRvalueKind::Use) {
    return zc::none;
  }
  const auto& resultOperand = resultAssign.value.useValue().operand;
  if (resultOperand.kind() != mir::MirOperandKind::Constant ||
      resultOperand.constantValue().type != function.resultType) {
    return zc::none;
  }
  auto resultLowered = lirOperandFor(resultOperand, resultCarrierValue);
  if (resultLowered == zc::none) { return zc::none; }
  const auto& returnValue = exit->terminator.returnValue().value;
  if (returnValue == zc::none) { return zc::none; }
  bool returnsResult = false;
  ZC_IF_SOME(value, returnValue) {
    returnsResult = value.kind() != mir::MirOperandKind::Constant &&
                    value.place().local() == resultDecl.id &&
                    value.place().projections().size() == 0;
  }
  if (!returnsResult) { return zc::none; }

  const uint32_t localOrdinal = localDecl.id.ordinal();
  const uint32_t tempOrdinal = tempDecl.id.ordinal();
  const uint32_t resultOrdinal = resultDecl.id.ordinal();

  auto entryId = LirBlockId::fromOrdinal(1);
  auto headerId = LirBlockId::fromOrdinal(2);
  auto bodyId = LirBlockId::fromOrdinal(3);
  auto exitId = LirBlockId::fromOrdinal(4);
  if (entryId == zc::none || headerId == zc::none || bodyId == zc::none || exitId == zc::none) {
    return zc::none;
  }

  zc::Vector<BasicBlock> blocks;
  {
    zc::Vector<Statement> entryStatements;
    entryStatements.add(Statement::assign(localOrdinal, zc::mv(ZC_REQUIRE_NONNULL(initLowered))));
    entryStatements.add(Statement::compare(tempOrdinal, cmpOp, Operand::localUse(localOrdinal),
                                           ZC_REQUIRE_NONNULL(condRightLowered).clone()));
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(entryId), zc::mv(entryStatements),
                          Terminator::gotoBlock(ZC_REQUIRE_NONNULL(headerId))));
  }
  {
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(headerId), zc::Vector<Statement>{},
                          Terminator::condBranch(tempOrdinal, ZC_REQUIRE_NONNULL(bodyId),
                                                 ZC_REQUIRE_NONNULL(exitId))));
  }
  {
    zc::Vector<Statement> bodyStatements;
    bodyStatements.add(Statement::arithmetic(localOrdinal, ZC_REQUIRE_NONNULL(arithOp),
                                             Operand::localUse(localOrdinal),
                                             zc::mv(ZC_REQUIRE_NONNULL(arithRightLowered))));
    bodyStatements.add(Statement::compare(tempOrdinal, cmpOp, Operand::localUse(localOrdinal),
                                          zc::mv(ZC_REQUIRE_NONNULL(condRightLowered))));
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(bodyId), zc::mv(bodyStatements),
                          Terminator::gotoBlock(breaksToExit ? ZC_REQUIRE_NONNULL(exitId)
                                                             : ZC_REQUIRE_NONNULL(headerId))));
  }
  {
    zc::Vector<Statement> exitStatements;
    exitStatements.add(Statement::assign(resultOrdinal, zc::mv(ZC_REQUIRE_NONNULL(resultLowered))));
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(exitId), zc::mv(exitStatements),
                          Terminator::returnLocal(resultOrdinal)));
  }

  zc::Vector<Local> parameters;
  for (size_t i = 0; i < parameterCount; ++i) {
    parameters.add(Local(function.locals[i].id.ordinal(), resultCarrierValue));
  }
  zc::Vector<Local> locals;
  locals.add(Local(localOrdinal, resultCarrierValue));
  locals.add(Local(tempOrdinal, tempCarrierValue));
  locals.add(Local(resultOrdinal, resultCarrierValue));

  // A parameter-free for-loop folds to the reserved no-argument
  // `zom.module_init` entry the runtime `_start` calls; a parameterized body
  // keeps an index-independent reserved symbol and stays object-only.
  zc::String symbol = zc::heapString(parameterCount == 0 ? "zom.module_init" : "zom.for_loop");
  zc::Vector<Function> functions;
  functions.add(Function(function.owner, zc::mv(symbol), resultCarrierValue, zc::mv(parameters),
                         zc::mv(locals), zc::mv(blocks)));
  return Module(zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerForLoopAccumulatorReturn(
    const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes) {
  // Admit only the verified reducible for-loop accumulator return shape,
  // re-checking the structure here: a parameter-local prefix, N integer user
  // locals (the
  // accumulators), one integer user local (the loop variable), a boolean
  // temporary (the comparison result), and an integer function-result local;
  // a four-block loop (or five-block when an if-guarded break is present)
  // whose entry initializes the accumulators and loop variable and computes
  // the first comparison, whose header switches on the temp, whose optional
  // guard block evaluates the break condition, whose body accumulates into
  // the accumulators, updates the loop variable, and re-computes the
  // comparison, and whose exit copies the first accumulator into the result
  // and returns it.
  if (function.kind != mir::MirFunctionKind::Function || function.sourceScopes.size() != 1 ||
      (function.blocks.size() != 4 && function.blocks.size() != 5) || function.locals.size() < 4) {
    return zc::none;
  }
  const bool hasGuard = function.blocks.size() == 5;

  size_t parameterCount = 0;
  while (parameterCount < function.locals.size() &&
         function.locals[parameterCount].kind == mir::MirLocalKind::Parameter) {
    ++parameterCount;
  }
  // N accumulators + init + temp + [breakTemp] + result = N + 3 (or N + 4
  // with a guard block) non-parameter locals.
  const size_t nonParamCount = function.locals.size() - parameterCount;
  const size_t expectedNonParam = hasGuard ? 5 : 4;
  if (nonParamCount < expectedNonParam) { return zc::none; }
  const size_t accCount = nonParamCount - (hasGuard ? 4 : 3);
  const auto& localDecl = function.locals[parameterCount + accCount];
  const auto& tempDecl = function.locals[parameterCount + accCount + 1];
  const auto& resultDecl = function.locals[parameterCount + accCount + (hasGuard ? 3 : 2)];
  if (localDecl.kind != mir::MirLocalKind::UserLocal ||
      tempDecl.kind != mir::MirLocalKind::Temporary ||
      resultDecl.kind != mir::MirLocalKind::FunctionResult ||
      resultDecl.type != function.resultType) {
    return zc::none;
  }
  if (hasGuard) {
    const auto& breakTempDecl = function.locals[parameterCount + accCount + 2];
    if (breakTempDecl.kind != mir::MirLocalKind::Temporary) { return zc::none; }
  }
  // Validate all accumulator locals.
  for (size_t k = 0; k < accCount; ++k) {
    if (function.locals[parameterCount + k].kind != mir::MirLocalKind::UserLocal) {
      return zc::none;
    }
  }

  auto resultCarrier = integerCarrierFor(function.resultType, semanticTypes);
  if (resultCarrier == zc::none) { return zc::none; }
  const auto resultCarrierValue = ZC_REQUIRE_NONNULL(resultCarrier);
  if (resultCarrierValue.kind() != ValueTypeKind::Integer) { return zc::none; }
  auto tempCarrier = boolCarrierFor(tempDecl.type, semanticTypes);
  if (tempCarrier == zc::none) { return zc::none; }
  const auto tempCarrierValue = ZC_REQUIRE_NONNULL(tempCarrier);
  for (size_t k = 0; k < accCount; ++k) {
    auto carrier = integerCarrierFor(function.locals[parameterCount + k].type, semanticTypes);
    if (carrier == zc::none || ZC_REQUIRE_NONNULL(carrier) != resultCarrierValue) {
      return zc::none;
    }
  }
  {
    auto carrier = integerCarrierFor(localDecl.type, semanticTypes);
    if (carrier == zc::none || ZC_REQUIRE_NONNULL(carrier) != resultCarrierValue) {
      return zc::none;
    }
  }
  for (size_t i = 0; i < parameterCount; ++i) {
    auto carrier = integerCarrierFor(function.locals[i].type, semanticTypes);
    if (carrier == zc::none || ZC_REQUIRE_NONNULL(carrier) != resultCarrierValue) {
      return zc::none;
    }
  }

  const auto& entry = function.blocks[0];
  if (entry.terminator.kind() != mir::MirTerminatorKind::Goto) { return zc::none; }
  // Resolve the loop CFG structurally via Goto and SwitchInt edges. Without a
  // guarded break: entry (Goto) -> header (SwitchInt) [true -> body], default
  // -> exit; with a guarded break: entry (Goto) -> header (SwitchInt) [true ->
  // guard], default -> exit; guard (SwitchInt) [true -> exit], default -> body.
  const mir::MirBasicBlock* header =
      mir::findBlockById(function, entry.terminator.gotoValue().target);
  if (header == nullptr || header == &entry) { return zc::none; }
  if (header->terminator.kind() != mir::MirTerminatorKind::SwitchInt) { return zc::none; }
  const auto& headerSwitch = header->terminator.switchIntValue();
  if (headerSwitch.arms.size() != 1) { return zc::none; }
  const auto* exit = mir::findBlockById(function, headerSwitch.defaultTarget);
  if (exit == nullptr || exit == header || exit == &entry) { return zc::none; }
  const mir::MirBasicBlock* guard = nullptr;
  const mir::MirBasicBlock* body = nullptr;
  if (hasGuard) {
    guard = mir::findBlockById(function, headerSwitch.arms[0].target);
    if (guard == nullptr || guard == header || guard == exit || guard == &entry) {
      return zc::none;
    }
    if (guard->terminator.kind() != mir::MirTerminatorKind::SwitchInt) { return zc::none; }
    const auto& guardSwitch = guard->terminator.switchIntValue();
    if (guardSwitch.arms.size() != 1) { return zc::none; }
    body = mir::findBlockById(function, guardSwitch.defaultTarget);
  } else {
    body = mir::findBlockById(function, headerSwitch.arms[0].target);
  }
  if (body == nullptr || body == header || body == exit || body == &entry) { return zc::none; }
  if (body->terminator.kind() != mir::MirTerminatorKind::Goto) { return zc::none; }

  // Entry: StorageLive(result); StorageLive(acc_k)...; StorageLive(local);
  // StorageLive(temp); [StorageLive(breakTemp);]
  // Assign(acc_k = constant, Initialize)...;
  // Assign(local = constant, Initialize);
  // Assign(temp = Comparison(op, copy(local), constant), Initialize);
  // Goto(header).
  const size_t expectedEntrySize = (hasGuard ? 6 : 5) + 2 * accCount;
  if (entry.statements.size() != expectedEntrySize) { return zc::none; }
  if (entry.statements[0].kind() != mir::MirStatementKind::StorageLive ||
      entry.statements[0].storageLocal() != resultDecl.id) {
    return zc::none;
  }
  for (size_t k = 0; k < accCount; ++k) {
    if (entry.statements[1 + k].kind() != mir::MirStatementKind::StorageLive ||
        entry.statements[1 + k].storageLocal() != function.locals[parameterCount + k].id) {
      return zc::none;
    }
  }
  const size_t initStorageLiveIndex = 1 + accCount;
  const size_t tempStorageLiveIndex = 2 + accCount;
  if (entry.statements[initStorageLiveIndex].kind() != mir::MirStatementKind::StorageLive ||
      entry.statements[initStorageLiveIndex].storageLocal() != localDecl.id ||
      entry.statements[tempStorageLiveIndex].kind() != mir::MirStatementKind::StorageLive ||
      entry.statements[tempStorageLiveIndex].storageLocal() != tempDecl.id) {
    return zc::none;
  }
  if (hasGuard) {
    const size_t breakStorageLiveIndex = 3 + accCount;
    const auto& breakTempDecl = function.locals[parameterCount + accCount + 2];
    if (entry.statements[breakStorageLiveIndex].kind() != mir::MirStatementKind::StorageLive ||
        entry.statements[breakStorageLiveIndex].storageLocal() != breakTempDecl.id) {
      return zc::none;
    }
  }
  // The break-condition StorageLive shifts all subsequent entry statements.
  const size_t entryOffset = hasGuard ? 1 : 0;
  // Entry accumulator inits.
  zc::Vector<zc::Maybe<Operand>> accInitLowered;
  for (size_t k = 0; k < accCount; ++k) {
    const size_t assignIndex = 3 + accCount + entryOffset + k;
    if (entry.statements[assignIndex].kind() != mir::MirStatementKind::Assign) { return zc::none; }
    const auto& accInitAssign = entry.statements[assignIndex].assignmentValue();
    if (accInitAssign.destination.local() != function.locals[parameterCount + k].id ||
        accInitAssign.destination.projections().size() != 0 ||
        accInitAssign.initialization != mir::MirInitializationKind::Initialize ||
        accInitAssign.value.kind() != mir::MirRvalueKind::Use) {
      return zc::none;
    }
    const auto& accInitOperand = accInitAssign.value.useValue().operand;
    if (accInitOperand.kind() != mir::MirOperandKind::Constant ||
        accInitOperand.constantValue().type != function.locals[parameterCount + k].type) {
      return zc::none;
    }
    auto lowered = lirOperandFor(accInitOperand, resultCarrierValue);
    if (lowered == zc::none) { return zc::none; }
    accInitLowered.add(zc::mv(lowered));
  }
  // Entry loop-variable init.
  const size_t initAssignIndex = 3 + 2 * accCount + entryOffset;
  if (entry.statements[initAssignIndex].kind() != mir::MirStatementKind::Assign) {
    return zc::none;
  }
  const auto& initAssign = entry.statements[initAssignIndex].assignmentValue();
  if (initAssign.destination.local() != localDecl.id ||
      initAssign.destination.projections().size() != 0 ||
      initAssign.initialization != mir::MirInitializationKind::Initialize ||
      initAssign.value.kind() != mir::MirRvalueKind::Use) {
    return zc::none;
  }
  const auto& initOperand = initAssign.value.useValue().operand;
  if (initOperand.kind() != mir::MirOperandKind::Constant ||
      initOperand.constantValue().type != localDecl.type) {
    return zc::none;
  }
  auto initLowered = lirOperandFor(initOperand, resultCarrierValue);
  if (initLowered == zc::none) { return zc::none; }
  // Entry condition comparison.
  const size_t entryCondIndex = 4 + 2 * accCount + entryOffset;
  if (entry.statements[entryCondIndex].kind() != mir::MirStatementKind::Assign) { return zc::none; }
  const auto& entryCondAssign = entry.statements[entryCondIndex].assignmentValue();
  if (entryCondAssign.destination.local() != tempDecl.id ||
      entryCondAssign.destination.projections().size() != 0 ||
      entryCondAssign.initialization != mir::MirInitializationKind::Initialize ||
      entryCondAssign.value.kind() != mir::MirRvalueKind::Comparison) {
    return zc::none;
  }
  const auto& entryComparison = entryCondAssign.value.comparisonValue();
  auto cmpOp = lirComparisonOpFor(entryComparison, semanticTypes);
  if (entryComparison.resultType != tempDecl.type) { return zc::none; }
  if (entryComparison.left.kind() != mir::MirOperandKind::Copy ||
      entryComparison.left.place().local() != localDecl.id ||
      entryComparison.left.place().projections().size() != 0) {
    return zc::none;
  }
  if (entryComparison.right.kind() != mir::MirOperandKind::Constant ||
      entryComparison.right.constantValue().type != localDecl.type) {
    return zc::none;
  }
  auto condRightLowered = lirOperandFor(entryComparison.right, resultCarrierValue);
  if (condRightLowered == zc::none) { return zc::none; }
  if (entry.terminator.kind() != mir::MirTerminatorKind::Goto ||
      entry.terminator.gotoValue().target != header->id) {
    return zc::none;
  }

  // Header: SwitchInt(copy(temp)) [true -> guard-or-body], default = exit.
  if (header->statements.size() != 0 ||
      header->terminator.kind() != mir::MirTerminatorKind::SwitchInt) {
    return zc::none;
  }
  const auto& switchInt = header->terminator.switchIntValue();
  const auto headerTrueTarget = hasGuard ? guard->id : body->id;
  if (switchInt.discriminant.kind() != mir::MirOperandKind::Copy ||
      switchInt.discriminant.place().local() != tempDecl.id ||
      switchInt.discriminant.place().projections().size() != 0 || switchInt.arms.size() != 1 ||
      switchInt.arms[0].target != headerTrueTarget || switchInt.defaultTarget != exit->id) {
    return zc::none;
  }

  // Guard: Assign(breakTemp = Comparison(op, copy(local), constant),
  // Overwrite); SwitchInt(copy(breakTemp)) [true -> exit], default = body.
  ComparisonOp breakCmpOp = ComparisonOp::Eq;
  zc::Maybe<Operand> breakCondRightLowered;
  uint32_t breakTempOrdinal = 0;
  if (hasGuard) {
    if (guard->statements.size() != 1 ||
        guard->statements[0].kind() != mir::MirStatementKind::Assign ||
        guard->terminator.kind() != mir::MirTerminatorKind::SwitchInt) {
      return zc::none;
    }
    const auto& breakTempDecl = function.locals[parameterCount + accCount + 2];
    const auto& guardAssign = guard->statements[0].assignmentValue();
    if (guardAssign.destination.local() != breakTempDecl.id ||
        guardAssign.destination.projections().size() != 0 ||
        guardAssign.initialization != mir::MirInitializationKind::Overwrite ||
        guardAssign.value.kind() != mir::MirRvalueKind::Comparison) {
      return zc::none;
    }
    const auto& guardComparison = guardAssign.value.comparisonValue();
    breakCmpOp = lirComparisonOpFor(guardComparison, semanticTypes);
    if (guardComparison.resultType != breakTempDecl.type) { return zc::none; }
    if (guardComparison.left.kind() != mir::MirOperandKind::Copy ||
        guardComparison.left.place().local() != localDecl.id ||
        guardComparison.left.place().projections().size() != 0) {
      return zc::none;
    }
    if (guardComparison.right.kind() != mir::MirOperandKind::Constant ||
        guardComparison.right.constantValue().type != localDecl.type) {
      return zc::none;
    }
    auto guardRightLowered = lirOperandFor(guardComparison.right, resultCarrierValue);
    if (guardRightLowered == zc::none) { return zc::none; }
    const auto& guardSwitch = guard->terminator.switchIntValue();
    if (guardSwitch.discriminant.kind() != mir::MirOperandKind::Copy ||
        guardSwitch.discriminant.place().local() != breakTempDecl.id ||
        guardSwitch.discriminant.place().projections().size() != 0 ||
        guardSwitch.arms.size() != 1 || guardSwitch.arms[0].target != exit->id ||
        guardSwitch.defaultTarget != body->id) {
      return zc::none;
    }
    breakCondRightLowered = zc::mv(guardRightLowered);
    breakTempOrdinal = breakTempDecl.id.ordinal();
  }

  // Body: Assign(acc_k = Arithmetic(op, copy(acc_k), copy(local)|constant),
  // Overwrite)...; Assign(local = Arithmetic(op, copy(local), constant),
  // Overwrite); Assign(temp = Comparison(op, copy(local), constant),
  // Overwrite); Goto(exit) for a trailing break or Goto(header) back-edge for
  // continue/fallthrough.
  const size_t expectedBodySize = 2 + accCount;
  if (body->statements.size() != expectedBodySize) { return zc::none; }
  for (size_t k = 0; k < accCount; ++k) {
    if (body->statements[k].kind() != mir::MirStatementKind::Assign) { return zc::none; }
  }
  if (body->statements[accCount].kind() != mir::MirStatementKind::Assign ||
      body->statements[accCount + 1].kind() != mir::MirStatementKind::Assign ||
      body->terminator.kind() != mir::MirTerminatorKind::Goto) {
    return zc::none;
  }
  const bool breaksToExit = body->terminator.gotoValue().target == exit->id;
  if (!breaksToExit && body->terminator.gotoValue().target != header->id) { return zc::none; }
  // Body accumulator arithmetic.
  zc::Vector<zc::Maybe<ArithmeticOp>> accArithOps;
  zc::Vector<bool> accArithRhsIsLiteral;
  zc::Vector<zc::Maybe<Operand>> accArithRhsLowered;
  for (size_t k = 0; k < accCount; ++k) {
    const auto& accArithAssign = body->statements[k].assignmentValue();
    if (accArithAssign.destination.local() != function.locals[parameterCount + k].id ||
        accArithAssign.destination.projections().size() != 0 ||
        accArithAssign.initialization != mir::MirInitializationKind::Overwrite ||
        accArithAssign.value.kind() != mir::MirRvalueKind::Arithmetic) {
      return zc::none;
    }
    const auto& accArithmetic = accArithAssign.value.arithmeticValue();
    auto accArithOp = lirArithmeticOpFor(accArithmetic, semanticTypes);
    if (accArithOp == zc::none) { return zc::none; }
    if (accArithmetic.resultType != function.locals[parameterCount + k].type) { return zc::none; }
    if (accArithmetic.left.kind() != mir::MirOperandKind::Copy ||
        accArithmetic.left.place().local() != function.locals[parameterCount + k].id ||
        accArithmetic.left.place().projections().size() != 0) {
      return zc::none;
    }
    // The right operand is either a copy of the init local or a constant.
    const bool rhsIsLiteral = accArithmetic.right.kind() == mir::MirOperandKind::Constant;
    if (rhsIsLiteral) {
      if (accArithmetic.right.constantValue().type != function.locals[parameterCount + k].type) {
        return zc::none;
      }
      auto rhsLowered = lirOperandFor(accArithmetic.right, resultCarrierValue);
      if (rhsLowered == zc::none) { return zc::none; }
      accArithRhsLowered.add(zc::mv(rhsLowered));
    } else {
      if (accArithmetic.right.kind() != mir::MirOperandKind::Copy ||
          accArithmetic.right.place().local() != localDecl.id ||
          accArithmetic.right.place().projections().size() != 0) {
        return zc::none;
      }
    }
    accArithOps.add(zc::mv(accArithOp));
    accArithRhsIsLiteral.add(rhsIsLiteral);
  }
  // Body update arithmetic.
  const auto& updateAssign = body->statements[accCount].assignmentValue();
  if (updateAssign.destination.local() != localDecl.id ||
      updateAssign.destination.projections().size() != 0 ||
      updateAssign.initialization != mir::MirInitializationKind::Overwrite ||
      updateAssign.value.kind() != mir::MirRvalueKind::Arithmetic) {
    return zc::none;
  }
  const auto& arithmetic = updateAssign.value.arithmeticValue();
  auto arithOp = lirArithmeticOpFor(arithmetic, semanticTypes);
  if (arithOp == zc::none) { return zc::none; }
  if (arithmetic.resultType != localDecl.type) { return zc::none; }
  if (arithmetic.left.kind() != mir::MirOperandKind::Copy ||
      arithmetic.left.place().local() != localDecl.id ||
      arithmetic.left.place().projections().size() != 0) {
    return zc::none;
  }
  if (arithmetic.right.kind() != mir::MirOperandKind::Constant ||
      arithmetic.right.constantValue().type != localDecl.type) {
    return zc::none;
  }
  auto arithRightLowered = lirOperandFor(arithmetic.right, resultCarrierValue);
  if (arithRightLowered == zc::none) { return zc::none; }
  // Body condition recompute.
  const auto& bodyCondAssign = body->statements[accCount + 1].assignmentValue();
  if (bodyCondAssign.destination.local() != tempDecl.id ||
      bodyCondAssign.destination.projections().size() != 0 ||
      bodyCondAssign.initialization != mir::MirInitializationKind::Overwrite ||
      bodyCondAssign.value.kind() != mir::MirRvalueKind::Comparison) {
    return zc::none;
  }
  const auto& bodyComparison = bodyCondAssign.value.comparisonValue();
  if (bodyComparison.op != entryComparison.op || bodyComparison.resultType != tempDecl.type) {
    return zc::none;
  }
  if (bodyComparison.left.kind() != mir::MirOperandKind::Copy ||
      bodyComparison.left.place().local() != localDecl.id ||
      bodyComparison.left.place().projections().size() != 0) {
    return zc::none;
  }
  if (bodyComparison.right.kind() != mir::MirOperandKind::Constant ||
      bodyComparison.right.constantValue().type != localDecl.type) {
    return zc::none;
  }

  // Exit: Assign(result = copy(acc_0), Initialize); Return(place-use result).
  if (exit->statements.size() != 1 || exit->statements[0].kind() != mir::MirStatementKind::Assign ||
      exit->terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& resultAssign = exit->statements[0].assignmentValue();
  if (resultAssign.destination.local() != resultDecl.id ||
      resultAssign.destination.projections().size() != 0 ||
      resultAssign.initialization != mir::MirInitializationKind::Initialize ||
      resultAssign.value.kind() != mir::MirRvalueKind::Use) {
    return zc::none;
  }
  const auto& resultOperand = resultAssign.value.useValue().operand;
  if (resultOperand.kind() != mir::MirOperandKind::Copy ||
      resultOperand.place().local() != function.locals[parameterCount].id ||
      resultOperand.place().projections().size() != 0) {
    return zc::none;
  }
  const auto& returnValue = exit->terminator.returnValue().value;
  if (returnValue == zc::none) { return zc::none; }
  bool returnsResult = false;
  ZC_IF_SOME(value, returnValue) {
    returnsResult = value.kind() != mir::MirOperandKind::Constant &&
                    value.place().local() == resultDecl.id &&
                    value.place().projections().size() == 0;
  }
  if (!returnsResult) { return zc::none; }

  zc::Vector<uint32_t> accOrdinals;
  for (size_t k = 0; k < accCount; ++k) {
    accOrdinals.add(function.locals[parameterCount + k].id.ordinal());
  }
  const uint32_t localOrdinal = localDecl.id.ordinal();
  const uint32_t tempOrdinal = tempDecl.id.ordinal();
  const uint32_t resultOrdinal = resultDecl.id.ordinal();

  auto entryId = LirBlockId::fromOrdinal(1);
  auto headerId = LirBlockId::fromOrdinal(2);
  auto guardId = LirBlockId::fromOrdinal(3);
  auto bodyId = LirBlockId::fromOrdinal(hasGuard ? 4 : 3);
  auto exitId = LirBlockId::fromOrdinal(hasGuard ? 5 : 4);
  if (entryId == zc::none || headerId == zc::none || bodyId == zc::none || exitId == zc::none ||
      (hasGuard && guardId == zc::none)) {
    return zc::none;
  }

  zc::Vector<BasicBlock> blocks;
  {
    zc::Vector<Statement> entryStatements;
    for (size_t k = 0; k < accCount; ++k) {
      entryStatements.add(
          Statement::assign(accOrdinals[k], zc::mv(ZC_REQUIRE_NONNULL(accInitLowered[k]))));
    }
    entryStatements.add(Statement::assign(localOrdinal, zc::mv(ZC_REQUIRE_NONNULL(initLowered))));
    entryStatements.add(Statement::compare(tempOrdinal, cmpOp, Operand::localUse(localOrdinal),
                                           ZC_REQUIRE_NONNULL(condRightLowered).clone()));
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(entryId), zc::mv(entryStatements),
                          Terminator::gotoBlock(ZC_REQUIRE_NONNULL(headerId))));
  }
  {
    const auto headerTrueId = hasGuard ? ZC_REQUIRE_NONNULL(guardId) : ZC_REQUIRE_NONNULL(bodyId);
    blocks.add(
        BasicBlock(ZC_REQUIRE_NONNULL(headerId), zc::Vector<Statement>{},
                   Terminator::condBranch(tempOrdinal, headerTrueId, ZC_REQUIRE_NONNULL(exitId))));
  }
  if (hasGuard) {
    zc::Vector<Statement> guardStatements;
    guardStatements.add(Statement::compare(breakTempOrdinal, breakCmpOp,
                                           Operand::localUse(localOrdinal),
                                           zc::mv(ZC_REQUIRE_NONNULL(breakCondRightLowered))));
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(guardId), zc::mv(guardStatements),
                          Terminator::condBranch(breakTempOrdinal, ZC_REQUIRE_NONNULL(exitId),
                                                 ZC_REQUIRE_NONNULL(bodyId))));
  }
  {
    zc::Vector<Statement> bodyStatements;
    for (size_t k = 0; k < accCount; ++k) {
      Operand rhsOperand = accArithRhsIsLiteral[k]
                               ? zc::mv(ZC_REQUIRE_NONNULL(accArithRhsLowered[k]))
                               : Operand::localUse(localOrdinal);
      bodyStatements.add(Statement::arithmetic(accOrdinals[k], ZC_REQUIRE_NONNULL(accArithOps[k]),
                                               Operand::localUse(accOrdinals[k]),
                                               zc::mv(rhsOperand)));
    }
    bodyStatements.add(Statement::arithmetic(localOrdinal, ZC_REQUIRE_NONNULL(arithOp),
                                             Operand::localUse(localOrdinal),
                                             zc::mv(ZC_REQUIRE_NONNULL(arithRightLowered))));
    bodyStatements.add(Statement::compare(tempOrdinal, cmpOp, Operand::localUse(localOrdinal),
                                          zc::mv(ZC_REQUIRE_NONNULL(condRightLowered))));
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(bodyId), zc::mv(bodyStatements),
                          Terminator::gotoBlock(breaksToExit ? ZC_REQUIRE_NONNULL(exitId)
                                                             : ZC_REQUIRE_NONNULL(headerId))));
  }
  {
    zc::Vector<Statement> exitStatements;
    exitStatements.add(Statement::assign(resultOrdinal, Operand::localUse(accOrdinals[0])));
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(exitId), zc::mv(exitStatements),
                          Terminator::returnLocal(resultOrdinal)));
  }

  zc::Vector<Local> parameters;
  for (size_t i = 0; i < parameterCount; ++i) {
    parameters.add(Local(function.locals[i].id.ordinal(), resultCarrierValue));
  }
  zc::Vector<Local> locals;
  for (size_t k = 0; k < accCount; ++k) { locals.add(Local(accOrdinals[k], resultCarrierValue)); }
  locals.add(Local(localOrdinal, resultCarrierValue));
  locals.add(Local(tempOrdinal, tempCarrierValue));
  if (hasGuard) { locals.add(Local(breakTempOrdinal, tempCarrierValue)); }
  locals.add(Local(resultOrdinal, resultCarrierValue));

  // A parameter-free for-loop accumulator folds to the reserved no-argument
  // `zom.module_init` entry the runtime `_start` calls; a parameterized body
  // keeps an index-independent reserved symbol and stays object-only.
  zc::String symbol =
      zc::heapString(parameterCount == 0 ? "zom.module_init" : "zom.for_loop_accumulator");
  zc::Vector<Function> functions;
  functions.add(Function(function.owner, zc::mv(symbol), resultCarrierValue, zc::mv(parameters),
                         zc::mv(locals), zc::mv(blocks)));
  return Module(zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerNestedForLoopAccumulatorReturn(
    const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes) {
  // Admit only the verified reducible nested for-loop accumulator return shape,
  // re-checking the structure here: a parameter-local prefix, N integer user
  // locals (the
  // accumulators), an integer outer loop-variable user local, a boolean outer
  // comparison temporary, an integer inner loop-variable user local, a boolean
  // inner comparison temporary, and an integer function-result local; a
  // seven-block nested loop whose outer entry initializes the accumulators and
  // outer loop variable and computes the first outer comparison, whose outer
  // header switches on the outer temp, whose inner entry initializes the inner
  // loop variable and computes the first inner comparison, whose inner header
  // switches on the inner temp, whose inner body accumulates into the
  // accumulators, updates the inner loop variable, and re-computes the inner
  // comparison, whose inner exit (outer continuation) updates the outer loop
  // variable and re-computes the outer comparison, and whose outer exit copies
  // the first accumulator into the result and returns it.
  if (function.kind != mir::MirFunctionKind::Function || function.sourceScopes.size() != 1 ||
      function.blocks.size() != 7 || function.locals.size() < 6) {
    return zc::none;
  }

  size_t parameterCount = 0;
  while (parameterCount < function.locals.size() &&
         function.locals[parameterCount].kind == mir::MirLocalKind::Parameter) {
    ++parameterCount;
  }
  // N accumulators + outer init + outer temp + inner init + inner temp + result
  // = N + 5 non-parameter locals.
  const size_t nonParamCount = function.locals.size() - parameterCount;
  if (nonParamCount < 6) { return zc::none; }
  const size_t accCount = nonParamCount - 5;
  const auto& outerInitDecl = function.locals[parameterCount + accCount];
  const auto& outerTempDecl = function.locals[parameterCount + accCount + 1];
  const auto& innerInitDecl = function.locals[parameterCount + accCount + 2];
  const auto& innerTempDecl = function.locals[parameterCount + accCount + 3];
  const auto& resultDecl = function.locals[parameterCount + accCount + 4];
  if (outerInitDecl.kind != mir::MirLocalKind::UserLocal ||
      outerTempDecl.kind != mir::MirLocalKind::Temporary ||
      innerInitDecl.kind != mir::MirLocalKind::UserLocal ||
      innerTempDecl.kind != mir::MirLocalKind::Temporary ||
      resultDecl.kind != mir::MirLocalKind::FunctionResult ||
      resultDecl.type != function.resultType) {
    return zc::none;
  }
  for (size_t k = 0; k < accCount; ++k) {
    if (function.locals[parameterCount + k].kind != mir::MirLocalKind::UserLocal) {
      return zc::none;
    }
  }

  auto resultCarrier = integerCarrierFor(function.resultType, semanticTypes);
  if (resultCarrier == zc::none) { return zc::none; }
  const auto resultCarrierValue = ZC_REQUIRE_NONNULL(resultCarrier);
  if (resultCarrierValue.kind() != ValueTypeKind::Integer) { return zc::none; }
  auto outerTempCarrier = boolCarrierFor(outerTempDecl.type, semanticTypes);
  if (outerTempCarrier == zc::none) { return zc::none; }
  const auto outerTempCarrierValue = ZC_REQUIRE_NONNULL(outerTempCarrier);
  auto innerTempCarrier = boolCarrierFor(innerTempDecl.type, semanticTypes);
  if (innerTempCarrier == zc::none) { return zc::none; }
  const auto innerTempCarrierValue = ZC_REQUIRE_NONNULL(innerTempCarrier);
  for (size_t k = 0; k < accCount; ++k) {
    auto carrier = integerCarrierFor(function.locals[parameterCount + k].type, semanticTypes);
    if (carrier == zc::none || ZC_REQUIRE_NONNULL(carrier) != resultCarrierValue) {
      return zc::none;
    }
  }
  {
    auto carrier = integerCarrierFor(outerInitDecl.type, semanticTypes);
    if (carrier == zc::none || ZC_REQUIRE_NONNULL(carrier) != resultCarrierValue) {
      return zc::none;
    }
  }
  {
    auto carrier = integerCarrierFor(innerInitDecl.type, semanticTypes);
    if (carrier == zc::none || ZC_REQUIRE_NONNULL(carrier) != resultCarrierValue) {
      return zc::none;
    }
  }
  for (size_t i = 0; i < parameterCount; ++i) {
    auto carrier = integerCarrierFor(function.locals[i].type, semanticTypes);
    if (carrier == zc::none || ZC_REQUIRE_NONNULL(carrier) != resultCarrierValue) {
      return zc::none;
    }
  }

  const auto& entry = function.blocks[0];
  const mir::MirBasicBlock* outerHeader = nullptr;
  const mir::MirBasicBlock* innerEntry = nullptr;
  const mir::MirBasicBlock* innerHeader = nullptr;
  const mir::MirBasicBlock* innerBody = nullptr;
  const mir::MirBasicBlock* outerCont = nullptr;
  const mir::MirBasicBlock* exit = nullptr;
  if (!mir::resolveNestedLoopCfg(function, outerHeader, innerEntry, innerHeader, innerBody,
                                 outerCont, exit)) {
    return zc::none;
  }

  // Entry: StorageLive(result); StorageLive(acc_k)...; StorageLive(outerInit);
  // StorageLive(outerTemp); StorageLive(innerInit); StorageLive(innerTemp);
  // Assign(acc_k = constant, Initialize)...;
  // Assign(outerInit = constant, Initialize);
  // Assign(outerTemp = Comparison(op, copy(outerInit), constant), Initialize);
  // Goto(outerHeader).
  const size_t expectedEntrySize = 7 + 2 * accCount;
  if (entry.statements.size() != expectedEntrySize) { return zc::none; }
  if (entry.statements[0].kind() != mir::MirStatementKind::StorageLive ||
      entry.statements[0].storageLocal() != resultDecl.id) {
    return zc::none;
  }
  for (size_t k = 0; k < accCount; ++k) {
    if (entry.statements[1 + k].kind() != mir::MirStatementKind::StorageLive ||
        entry.statements[1 + k].storageLocal() != function.locals[parameterCount + k].id) {
      return zc::none;
    }
  }
  const size_t outerInitStorageLiveIndex = 1 + accCount;
  const size_t outerTempStorageLiveIndex = 2 + accCount;
  const size_t innerInitStorageLiveIndex = 3 + accCount;
  const size_t innerTempStorageLiveIndex = 4 + accCount;
  if (entry.statements[outerInitStorageLiveIndex].kind() != mir::MirStatementKind::StorageLive ||
      entry.statements[outerInitStorageLiveIndex].storageLocal() != outerInitDecl.id ||
      entry.statements[outerTempStorageLiveIndex].kind() != mir::MirStatementKind::StorageLive ||
      entry.statements[outerTempStorageLiveIndex].storageLocal() != outerTempDecl.id ||
      entry.statements[innerInitStorageLiveIndex].kind() != mir::MirStatementKind::StorageLive ||
      entry.statements[innerInitStorageLiveIndex].storageLocal() != innerInitDecl.id ||
      entry.statements[innerTempStorageLiveIndex].kind() != mir::MirStatementKind::StorageLive ||
      entry.statements[innerTempStorageLiveIndex].storageLocal() != innerTempDecl.id) {
    return zc::none;
  }
  // Entry accumulator inits.
  zc::Vector<zc::Maybe<Operand>> accInitLowered;
  for (size_t k = 0; k < accCount; ++k) {
    const size_t assignIndex = 5 + accCount + k;
    if (entry.statements[assignIndex].kind() != mir::MirStatementKind::Assign) { return zc::none; }
    const auto& accInitAssign = entry.statements[assignIndex].assignmentValue();
    if (accInitAssign.destination.local() != function.locals[parameterCount + k].id ||
        accInitAssign.destination.projections().size() != 0 ||
        accInitAssign.initialization != mir::MirInitializationKind::Initialize ||
        accInitAssign.value.kind() != mir::MirRvalueKind::Use) {
      return zc::none;
    }
    const auto& accInitOperand = accInitAssign.value.useValue().operand;
    if (accInitOperand.kind() != mir::MirOperandKind::Constant ||
        accInitOperand.constantValue().type != function.locals[parameterCount + k].type) {
      return zc::none;
    }
    auto lowered = lirOperandFor(accInitOperand, resultCarrierValue);
    if (lowered == zc::none) { return zc::none; }
    accInitLowered.add(zc::mv(lowered));
  }
  // Entry outer loop-variable init.
  const size_t outerInitAssignIndex = 5 + 2 * accCount;
  if (entry.statements[outerInitAssignIndex].kind() != mir::MirStatementKind::Assign) {
    return zc::none;
  }
  const auto& outerInitAssign = entry.statements[outerInitAssignIndex].assignmentValue();
  if (outerInitAssign.destination.local() != outerInitDecl.id ||
      outerInitAssign.destination.projections().size() != 0 ||
      outerInitAssign.initialization != mir::MirInitializationKind::Initialize ||
      outerInitAssign.value.kind() != mir::MirRvalueKind::Use) {
    return zc::none;
  }
  const auto& outerInitOperand = outerInitAssign.value.useValue().operand;
  if (outerInitOperand.kind() != mir::MirOperandKind::Constant ||
      outerInitOperand.constantValue().type != outerInitDecl.type) {
    return zc::none;
  }
  auto outerInitLowered = lirOperandFor(outerInitOperand, resultCarrierValue);
  if (outerInitLowered == zc::none) { return zc::none; }
  // Entry outer condition comparison.
  const size_t outerCondIndex = 6 + 2 * accCount;
  if (entry.statements[outerCondIndex].kind() != mir::MirStatementKind::Assign) { return zc::none; }
  const auto& outerCondAssign = entry.statements[outerCondIndex].assignmentValue();
  if (outerCondAssign.destination.local() != outerTempDecl.id ||
      outerCondAssign.destination.projections().size() != 0 ||
      outerCondAssign.initialization != mir::MirInitializationKind::Initialize ||
      outerCondAssign.value.kind() != mir::MirRvalueKind::Comparison) {
    return zc::none;
  }
  const auto& outerComparison = outerCondAssign.value.comparisonValue();
  auto outerCmpOp = lirComparisonOpFor(outerComparison, semanticTypes);
  if (outerComparison.resultType != outerTempDecl.type) { return zc::none; }
  if (outerComparison.left.kind() != mir::MirOperandKind::Copy ||
      outerComparison.left.place().local() != outerInitDecl.id ||
      outerComparison.left.place().projections().size() != 0) {
    return zc::none;
  }
  if (outerComparison.right.kind() != mir::MirOperandKind::Constant ||
      outerComparison.right.constantValue().type != outerInitDecl.type) {
    return zc::none;
  }
  auto outerCondRightLowered = lirOperandFor(outerComparison.right, resultCarrierValue);
  if (outerCondRightLowered == zc::none) { return zc::none; }
  if (entry.terminator.kind() != mir::MirTerminatorKind::Goto ||
      entry.terminator.gotoValue().target != outerHeader->id) {
    return zc::none;
  }

  // Outer header: SwitchInt(copy(outerTemp)) [true -> innerEntry], default = exit.
  if (outerHeader->statements.size() != 0 ||
      outerHeader->terminator.kind() != mir::MirTerminatorKind::SwitchInt) {
    return zc::none;
  }
  const auto& outerSwitch = outerHeader->terminator.switchIntValue();
  if (outerSwitch.discriminant.kind() != mir::MirOperandKind::Copy ||
      outerSwitch.discriminant.place().local() != outerTempDecl.id ||
      outerSwitch.discriminant.place().projections().size() != 0 || outerSwitch.arms.size() != 1 ||
      outerSwitch.arms[0].target != innerEntry->id || outerSwitch.defaultTarget != exit->id) {
    return zc::none;
  }

  // Inner entry: Assign(innerInit = constant, Overwrite);
  // Assign(innerTemp = Comparison(op, copy(innerInit), constant), Overwrite);
  // Goto(innerHeader). Overwrite because the inner entry is inside the outer
  // loop and re-executed on subsequent outer iterations.
  if (innerEntry->statements.size() != 2 ||
      innerEntry->statements[0].kind() != mir::MirStatementKind::Assign ||
      innerEntry->statements[1].kind() != mir::MirStatementKind::Assign ||
      innerEntry->terminator.kind() != mir::MirTerminatorKind::Goto ||
      innerEntry->terminator.gotoValue().target != innerHeader->id) {
    return zc::none;
  }
  const auto& innerInitAssign = innerEntry->statements[0].assignmentValue();
  if (innerInitAssign.destination.local() != innerInitDecl.id ||
      innerInitAssign.destination.projections().size() != 0 ||
      innerInitAssign.initialization != mir::MirInitializationKind::Overwrite ||
      innerInitAssign.value.kind() != mir::MirRvalueKind::Use) {
    return zc::none;
  }
  const auto& innerInitOperand = innerInitAssign.value.useValue().operand;
  if (innerInitOperand.kind() != mir::MirOperandKind::Constant ||
      innerInitOperand.constantValue().type != innerInitDecl.type) {
    return zc::none;
  }
  auto innerInitLowered = lirOperandFor(innerInitOperand, resultCarrierValue);
  if (innerInitLowered == zc::none) { return zc::none; }
  const auto& innerCondAssign = innerEntry->statements[1].assignmentValue();
  if (innerCondAssign.destination.local() != innerTempDecl.id ||
      innerCondAssign.destination.projections().size() != 0 ||
      innerCondAssign.initialization != mir::MirInitializationKind::Overwrite ||
      innerCondAssign.value.kind() != mir::MirRvalueKind::Comparison) {
    return zc::none;
  }
  const auto& innerComparison = innerCondAssign.value.comparisonValue();
  auto innerCmpOp = lirComparisonOpFor(innerComparison, semanticTypes);
  if (innerComparison.resultType != innerTempDecl.type) { return zc::none; }
  if (innerComparison.left.kind() != mir::MirOperandKind::Copy ||
      innerComparison.left.place().local() != innerInitDecl.id ||
      innerComparison.left.place().projections().size() != 0) {
    return zc::none;
  }
  if (innerComparison.right.kind() != mir::MirOperandKind::Constant ||
      innerComparison.right.constantValue().type != innerInitDecl.type) {
    return zc::none;
  }
  auto innerCondRightLowered = lirOperandFor(innerComparison.right, resultCarrierValue);
  if (innerCondRightLowered == zc::none) { return zc::none; }

  // Inner header: SwitchInt(copy(innerTemp)) [true -> innerBody], default = outerCont->
  if (innerHeader->statements.size() != 0 ||
      innerHeader->terminator.kind() != mir::MirTerminatorKind::SwitchInt) {
    return zc::none;
  }
  const auto& innerSwitch = innerHeader->terminator.switchIntValue();
  if (innerSwitch.discriminant.kind() != mir::MirOperandKind::Copy ||
      innerSwitch.discriminant.place().local() != innerTempDecl.id ||
      innerSwitch.discriminant.place().projections().size() != 0 || innerSwitch.arms.size() != 1 ||
      innerSwitch.arms[0].target != innerBody->id || innerSwitch.defaultTarget != outerCont->id) {
    return zc::none;
  }

  // Inner body: Assign(acc_k = Arithmetic(op, copy(acc_k), copy(innerInit)|constant),
  // Overwrite)...; Assign(innerInit = Arithmetic(op, copy(innerInit), constant),
  // Overwrite); Assign(innerTemp = Comparison(op, copy(innerInit), constant),
  // Overwrite); Goto(innerHeader).
  // A labeled break/continue targeting the outer loop skips the inner update
  // write and re-compare entirely, leaving only the accumulator writes. The
  // terminator target distinguishes break (exit) from continue (outerCont).
  const bool innerBreakTargetsOuter =
      innerBody->statements.size() == accCount &&
      innerBody->terminator.kind() == mir::MirTerminatorKind::Goto &&
      innerBody->terminator.gotoValue().target == exit->id;
  const bool innerContinueTargetsOuter =
      innerBody->statements.size() == accCount &&
      innerBody->terminator.kind() == mir::MirTerminatorKind::Goto &&
      innerBody->terminator.gotoValue().target == outerCont->id;
  const bool innerTargetsEnclosing = innerBreakTargetsOuter || innerContinueTargetsOuter;
  const size_t expectedInnerBodySize = innerTargetsEnclosing ? accCount : 2 + accCount;
  if (innerBody->statements.size() != expectedInnerBodySize) { return zc::none; }
  for (size_t k = 0; k < accCount; ++k) {
    if (innerBody->statements[k].kind() != mir::MirStatementKind::Assign) { return zc::none; }
  }
  if (!innerTargetsEnclosing) {
    if (innerBody->statements[accCount].kind() != mir::MirStatementKind::Assign ||
        innerBody->statements[accCount + 1].kind() != mir::MirStatementKind::Assign ||
        innerBody->terminator.kind() != mir::MirTerminatorKind::Goto ||
        innerBody->terminator.gotoValue().target != innerHeader->id) {
      return zc::none;
    }
  }
  // Inner body accumulator arithmetic.
  zc::Vector<zc::Maybe<ArithmeticOp>> accArithOps;
  zc::Vector<bool> accArithRhsIsLiteral;
  zc::Vector<zc::Maybe<Operand>> accArithRhsLowered;
  for (size_t k = 0; k < accCount; ++k) {
    const auto& accArithAssign = innerBody->statements[k].assignmentValue();
    if (accArithAssign.destination.local() != function.locals[parameterCount + k].id ||
        accArithAssign.destination.projections().size() != 0 ||
        accArithAssign.initialization != mir::MirInitializationKind::Overwrite ||
        accArithAssign.value.kind() != mir::MirRvalueKind::Arithmetic) {
      return zc::none;
    }
    const auto& accArithmetic = accArithAssign.value.arithmeticValue();
    auto accArithOp = lirArithmeticOpFor(accArithmetic, semanticTypes);
    if (accArithOp == zc::none) { return zc::none; }
    if (accArithmetic.resultType != function.locals[parameterCount + k].type) { return zc::none; }
    if (accArithmetic.left.kind() != mir::MirOperandKind::Copy ||
        accArithmetic.left.place().local() != function.locals[parameterCount + k].id ||
        accArithmetic.left.place().projections().size() != 0) {
      return zc::none;
    }
    const bool rhsIsLiteral = accArithmetic.right.kind() == mir::MirOperandKind::Constant;
    if (rhsIsLiteral) {
      if (accArithmetic.right.constantValue().type != function.locals[parameterCount + k].type) {
        return zc::none;
      }
      auto rhsLowered = lirOperandFor(accArithmetic.right, resultCarrierValue);
      if (rhsLowered == zc::none) { return zc::none; }
      accArithRhsLowered.add(zc::mv(rhsLowered));
    } else {
      if (accArithmetic.right.kind() != mir::MirOperandKind::Copy ||
          accArithmetic.right.place().local() != innerInitDecl.id ||
          accArithmetic.right.place().projections().size() != 0) {
        return zc::none;
      }
    }
    accArithOps.add(zc::mv(accArithOp));
    accArithRhsIsLiteral.add(rhsIsLiteral);
  }
  // Inner body update arithmetic (skipped for labeled break/continue).
  zc::Maybe<ArithmeticOp> innerArithOp;
  zc::Maybe<Operand> innerArithRightLowered;
  if (!innerTargetsEnclosing) {
    const auto& innerUpdateAssign = innerBody->statements[accCount].assignmentValue();
    if (innerUpdateAssign.destination.local() != innerInitDecl.id ||
        innerUpdateAssign.destination.projections().size() != 0 ||
        innerUpdateAssign.initialization != mir::MirInitializationKind::Overwrite ||
        innerUpdateAssign.value.kind() != mir::MirRvalueKind::Arithmetic) {
      return zc::none;
    }
    const auto& innerArithmetic = innerUpdateAssign.value.arithmeticValue();
    innerArithOp = lirArithmeticOpFor(innerArithmetic, semanticTypes);
    if (innerArithOp == zc::none) { return zc::none; }
    if (innerArithmetic.resultType != innerInitDecl.type) { return zc::none; }
    if (innerArithmetic.left.kind() != mir::MirOperandKind::Copy ||
        innerArithmetic.left.place().local() != innerInitDecl.id ||
        innerArithmetic.left.place().projections().size() != 0) {
      return zc::none;
    }
    if (innerArithmetic.right.kind() != mir::MirOperandKind::Constant ||
        innerArithmetic.right.constantValue().type != innerInitDecl.type) {
      return zc::none;
    }
    innerArithRightLowered = lirOperandFor(innerArithmetic.right, resultCarrierValue);
    if (innerArithRightLowered == zc::none) { return zc::none; }
    // Inner body condition recompute.
    const auto& innerBodyCondAssign = innerBody->statements[accCount + 1].assignmentValue();
    if (innerBodyCondAssign.destination.local() != innerTempDecl.id ||
        innerBodyCondAssign.destination.projections().size() != 0 ||
        innerBodyCondAssign.initialization != mir::MirInitializationKind::Overwrite ||
        innerBodyCondAssign.value.kind() != mir::MirRvalueKind::Comparison) {
      return zc::none;
    }
    const auto& innerBodyComparison = innerBodyCondAssign.value.comparisonValue();
    if (innerBodyComparison.op != innerComparison.op ||
        innerBodyComparison.resultType != innerTempDecl.type) {
      return zc::none;
    }
    if (innerBodyComparison.left.kind() != mir::MirOperandKind::Copy ||
        innerBodyComparison.left.place().local() != innerInitDecl.id ||
        innerBodyComparison.left.place().projections().size() != 0) {
      return zc::none;
    }
    if (innerBodyComparison.right.kind() != mir::MirOperandKind::Constant ||
        innerBodyComparison.right.constantValue().type != innerInitDecl.type) {
      return zc::none;
    }
  }

  // Outer continuation: Assign(outerInit = Arithmetic(op, copy(outerInit), constant),
  // Overwrite); Assign(outerTemp = Comparison(op, copy(outerInit), constant),
  // Overwrite); Goto(outerHeader).
  if (outerCont->statements.size() != 2 ||
      outerCont->statements[0].kind() != mir::MirStatementKind::Assign ||
      outerCont->statements[1].kind() != mir::MirStatementKind::Assign ||
      outerCont->terminator.kind() != mir::MirTerminatorKind::Goto ||
      outerCont->terminator.gotoValue().target != outerHeader->id) {
    return zc::none;
  }
  const auto& outerUpdateAssign = outerCont->statements[0].assignmentValue();
  if (outerUpdateAssign.destination.local() != outerInitDecl.id ||
      outerUpdateAssign.destination.projections().size() != 0 ||
      outerUpdateAssign.initialization != mir::MirInitializationKind::Overwrite ||
      outerUpdateAssign.value.kind() != mir::MirRvalueKind::Arithmetic) {
    return zc::none;
  }
  const auto& outerArithmetic = outerUpdateAssign.value.arithmeticValue();
  auto outerArithOp = lirArithmeticOpFor(outerArithmetic, semanticTypes);
  if (outerArithOp == zc::none) { return zc::none; }
  if (outerArithmetic.resultType != outerInitDecl.type) { return zc::none; }
  if (outerArithmetic.left.kind() != mir::MirOperandKind::Copy ||
      outerArithmetic.left.place().local() != outerInitDecl.id ||
      outerArithmetic.left.place().projections().size() != 0) {
    return zc::none;
  }
  if (outerArithmetic.right.kind() != mir::MirOperandKind::Constant ||
      outerArithmetic.right.constantValue().type != outerInitDecl.type) {
    return zc::none;
  }
  auto outerArithRightLowered = lirOperandFor(outerArithmetic.right, resultCarrierValue);
  if (outerArithRightLowered == zc::none) { return zc::none; }
  const auto& outerContCondAssign = outerCont->statements[1].assignmentValue();
  if (outerContCondAssign.destination.local() != outerTempDecl.id ||
      outerContCondAssign.destination.projections().size() != 0 ||
      outerContCondAssign.initialization != mir::MirInitializationKind::Overwrite ||
      outerContCondAssign.value.kind() != mir::MirRvalueKind::Comparison) {
    return zc::none;
  }
  const auto& outerContComparison = outerContCondAssign.value.comparisonValue();
  if (outerContComparison.op != outerComparison.op ||
      outerContComparison.resultType != outerTempDecl.type) {
    return zc::none;
  }
  if (outerContComparison.left.kind() != mir::MirOperandKind::Copy ||
      outerContComparison.left.place().local() != outerInitDecl.id ||
      outerContComparison.left.place().projections().size() != 0) {
    return zc::none;
  }
  if (outerContComparison.right.kind() != mir::MirOperandKind::Constant ||
      outerContComparison.right.constantValue().type != outerInitDecl.type) {
    return zc::none;
  }

  // Exit: Assign(result = copy(acc_0), Initialize); Return(place-use result).
  if (exit->statements.size() != 1 || exit->statements[0].kind() != mir::MirStatementKind::Assign ||
      exit->terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& resultAssign = exit->statements[0].assignmentValue();
  if (resultAssign.destination.local() != resultDecl.id ||
      resultAssign.destination.projections().size() != 0 ||
      resultAssign.initialization != mir::MirInitializationKind::Initialize ||
      resultAssign.value.kind() != mir::MirRvalueKind::Use) {
    return zc::none;
  }
  const auto& resultOperand = resultAssign.value.useValue().operand;
  if (resultOperand.kind() != mir::MirOperandKind::Copy ||
      resultOperand.place().local() != function.locals[parameterCount].id ||
      resultOperand.place().projections().size() != 0) {
    return zc::none;
  }
  const auto& returnValue = exit->terminator.returnValue().value;
  if (returnValue == zc::none) { return zc::none; }
  bool returnsResult = false;
  ZC_IF_SOME(value, returnValue) {
    returnsResult = value.kind() != mir::MirOperandKind::Constant &&
                    value.place().local() == resultDecl.id &&
                    value.place().projections().size() == 0;
  }
  if (!returnsResult) { return zc::none; }

  zc::Vector<uint32_t> accOrdinals;
  for (size_t k = 0; k < accCount; ++k) {
    accOrdinals.add(function.locals[parameterCount + k].id.ordinal());
  }
  const uint32_t outerInitOrdinal = outerInitDecl.id.ordinal();
  const uint32_t outerTempOrdinal = outerTempDecl.id.ordinal();
  const uint32_t innerInitOrdinal = innerInitDecl.id.ordinal();
  const uint32_t innerTempOrdinal = innerTempDecl.id.ordinal();
  const uint32_t resultOrdinal = resultDecl.id.ordinal();

  auto entryId = LirBlockId::fromOrdinal(1);
  auto outerHeaderId = LirBlockId::fromOrdinal(2);
  auto innerEntryId = LirBlockId::fromOrdinal(3);
  auto innerHeaderId = LirBlockId::fromOrdinal(4);
  auto innerBodyId = LirBlockId::fromOrdinal(5);
  auto outerContId = LirBlockId::fromOrdinal(6);
  auto exitId = LirBlockId::fromOrdinal(7);
  if (entryId == zc::none || outerHeaderId == zc::none || innerEntryId == zc::none ||
      innerHeaderId == zc::none || innerBodyId == zc::none || outerContId == zc::none ||
      exitId == zc::none) {
    return zc::none;
  }

  zc::Vector<BasicBlock> blocks;
  // bb1 outer entry.
  {
    zc::Vector<Statement> entryStatements;
    for (size_t k = 0; k < accCount; ++k) {
      entryStatements.add(
          Statement::assign(accOrdinals[k], zc::mv(ZC_REQUIRE_NONNULL(accInitLowered[k]))));
    }
    entryStatements.add(
        Statement::assign(outerInitOrdinal, zc::mv(ZC_REQUIRE_NONNULL(outerInitLowered))));
    entryStatements.add(Statement::compare(outerTempOrdinal, outerCmpOp,
                                           Operand::localUse(outerInitOrdinal),
                                           ZC_REQUIRE_NONNULL(outerCondRightLowered).clone()));
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(entryId), zc::mv(entryStatements),
                          Terminator::gotoBlock(ZC_REQUIRE_NONNULL(outerHeaderId))));
  }
  // bb2 outer header.
  {
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(outerHeaderId), zc::Vector<Statement>{},
                          Terminator::condBranch(outerTempOrdinal, ZC_REQUIRE_NONNULL(innerEntryId),
                                                 ZC_REQUIRE_NONNULL(exitId))));
  }
  // bb3 inner entry.
  {
    zc::Vector<Statement> innerEntryStatements;
    innerEntryStatements.add(
        Statement::assign(innerInitOrdinal, zc::mv(ZC_REQUIRE_NONNULL(innerInitLowered))));
    innerEntryStatements.add(Statement::compare(innerTempOrdinal, innerCmpOp,
                                                Operand::localUse(innerInitOrdinal),
                                                ZC_REQUIRE_NONNULL(innerCondRightLowered).clone()));
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(innerEntryId), zc::mv(innerEntryStatements),
                          Terminator::gotoBlock(ZC_REQUIRE_NONNULL(innerHeaderId))));
  }
  // bb4 inner header.
  {
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(innerHeaderId), zc::Vector<Statement>{},
                          Terminator::condBranch(innerTempOrdinal, ZC_REQUIRE_NONNULL(innerBodyId),
                                                 ZC_REQUIRE_NONNULL(outerContId))));
  }
  // bb5 inner body.
  {
    zc::Vector<Statement> innerBodyStatements;
    for (size_t k = 0; k < accCount; ++k) {
      Operand rhsOperand = accArithRhsIsLiteral[k]
                               ? zc::mv(ZC_REQUIRE_NONNULL(accArithRhsLowered[k]))
                               : Operand::localUse(innerInitOrdinal);
      innerBodyStatements.add(
          Statement::arithmetic(accOrdinals[k], ZC_REQUIRE_NONNULL(accArithOps[k]),
                                Operand::localUse(accOrdinals[k]), zc::mv(rhsOperand)));
    }
    LirBlockId innerBodyTarget =
        innerBreakTargetsOuter ? ZC_REQUIRE_NONNULL(exitId)
                               : (innerContinueTargetsOuter ? ZC_REQUIRE_NONNULL(outerContId)
                                                            : ZC_REQUIRE_NONNULL(innerHeaderId));
    if (!innerTargetsEnclosing) {
      innerBodyStatements.add(Statement::arithmetic(
          innerInitOrdinal, ZC_REQUIRE_NONNULL(innerArithOp), Operand::localUse(innerInitOrdinal),
          zc::mv(ZC_REQUIRE_NONNULL(innerArithRightLowered))));
      innerBodyStatements.add(
          Statement::compare(innerTempOrdinal, innerCmpOp, Operand::localUse(innerInitOrdinal),
                             zc::mv(ZC_REQUIRE_NONNULL(innerCondRightLowered))));
    }
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(innerBodyId), zc::mv(innerBodyStatements),
                          Terminator::gotoBlock(innerBodyTarget)));
  }
  // bb6 outer continuation->
  {
    zc::Vector<Statement> outerContStatements;
    outerContStatements.add(Statement::arithmetic(
        outerInitOrdinal, ZC_REQUIRE_NONNULL(outerArithOp), Operand::localUse(outerInitOrdinal),
        zc::mv(ZC_REQUIRE_NONNULL(outerArithRightLowered))));
    outerContStatements.add(Statement::compare(outerTempOrdinal, outerCmpOp,
                                               Operand::localUse(outerInitOrdinal),
                                               zc::mv(ZC_REQUIRE_NONNULL(outerCondRightLowered))));
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(outerContId), zc::mv(outerContStatements),
                          Terminator::gotoBlock(ZC_REQUIRE_NONNULL(outerHeaderId))));
  }
  // bb7 outer exit.
  {
    zc::Vector<Statement> exitStatements;
    exitStatements.add(Statement::assign(resultOrdinal, Operand::localUse(accOrdinals[0])));
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(exitId), zc::mv(exitStatements),
                          Terminator::returnLocal(resultOrdinal)));
  }

  zc::Vector<Local> parameters;
  for (size_t i = 0; i < parameterCount; ++i) {
    parameters.add(Local(function.locals[i].id.ordinal(), resultCarrierValue));
  }
  zc::Vector<Local> locals;
  for (size_t k = 0; k < accCount; ++k) { locals.add(Local(accOrdinals[k], resultCarrierValue)); }
  locals.add(Local(outerInitOrdinal, resultCarrierValue));
  locals.add(Local(outerTempOrdinal, outerTempCarrierValue));
  locals.add(Local(innerInitOrdinal, resultCarrierValue));
  locals.add(Local(innerTempOrdinal, innerTempCarrierValue));
  locals.add(Local(resultOrdinal, resultCarrierValue));

  // A parameter-free nested for-loop accumulator folds to the reserved
  // no-argument `zom.module_init` entry the runtime `_start` calls.
  zc::String symbol =
      zc::heapString(parameterCount == 0 ? "zom.module_init" : "zom.nested_for_loop_accumulator");
  zc::Vector<Function> functions;
  functions.add(Function(function.owner, zc::mv(symbol), resultCarrierValue, zc::mv(parameters),
                         zc::mv(locals), zc::mv(blocks)));
  return Module(zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerEqualityConditionalReturn(
    const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes) {
  AggregateTypeTable aggregateTypes;
  // Admit only the verified comparison-driven conditional shape, re-checking
  // the structure here: N integer parameters, a result local, and a bool
  // temporary; a four-block
  // diamond that computes the temp from a Comparison and switches on it.
  if (function.kind != mir::MirFunctionKind::Function || function.sourceScopes.size() != 1 ||
      function.blocks.size() != 4 || function.locals.size() < 3) {
    return zc::none;
  }
  const size_t parameterCount = function.locals.size() - 2;
  const auto& resultLocalDecl = function.locals[parameterCount];
  const auto& tempLocalDecl = function.locals[parameterCount + 1];
  if (resultLocalDecl.kind != mir::MirLocalKind::FunctionResult ||
      resultLocalDecl.type != function.resultType ||
      tempLocalDecl.kind != mir::MirLocalKind::Temporary) {
    return zc::none;
  }
  for (size_t i = 0; i < parameterCount; ++i) {
    if (function.locals[i].kind != mir::MirLocalKind::Parameter) { return zc::none; }
  }

  auto resultCarrier = integerCarrierFor(function.resultType, semanticTypes);
  if (resultCarrier == zc::none) { return zc::none; }
  const auto resultCarrierValue = ZC_REQUIRE_NONNULL(resultCarrier);
  auto tempCarrier = boolCarrierFor(tempLocalDecl.type, semanticTypes);
  if (tempCarrier == zc::none) { return zc::none; }
  const auto tempCarrierValue = ZC_REQUIRE_NONNULL(tempCarrier);

  const uint32_t resultOrdinal = resultLocalDecl.id.ordinal();
  const uint32_t tempOrdinal = tempLocalDecl.id.ordinal();

  const auto& entry = function.blocks[0];
  const mir::MirBasicBlock* thenBlock = nullptr;
  const mir::MirBasicBlock* elseBlock = nullptr;
  const mir::MirBasicBlock* joinBlock = nullptr;
  if (!mir::resolveDiamondCfg(function, thenBlock, elseBlock, joinBlock)) { return zc::none; }

  // Entry: StorageLive(result), StorageLive(temp), Assign(temp = Comparison),
  // SwitchInt(copy temp) [true -> then], default = else.
  if (entry.statements.size() != 3 ||
      entry.statements[0].kind() != mir::MirStatementKind::StorageLive ||
      entry.statements[0].storageLocal() != resultLocalDecl.id ||
      entry.statements[1].kind() != mir::MirStatementKind::StorageLive ||
      entry.statements[1].storageLocal() != tempLocalDecl.id ||
      entry.statements[2].kind() != mir::MirStatementKind::Assign ||
      entry.terminator.kind() != mir::MirTerminatorKind::SwitchInt) {
    return zc::none;
  }
  const auto& tempAssign = entry.statements[2].assignmentValue();
  const bool isLogicalCondition =
      tempAssign.value.kind() == mir::MirRvalueKind::Arithmetic &&
      (tempAssign.value.arithmeticValue().op == mir::MirArithmeticOperator::BitAnd ||
       tempAssign.value.arithmeticValue().op == mir::MirArithmeticOperator::BitOr);
  if (tempAssign.destination.local() != tempLocalDecl.id ||
      tempAssign.destination.projections().size() != 0 ||
      (tempAssign.value.kind() != mir::MirRvalueKind::Comparison &&
       tempAssign.value.kind() != mir::MirRvalueKind::Arithmetic)) {
    return zc::none;
  }
  // The condition operands must resolve to integer carriers (comparison) or
  // bool carriers (logical short-circuit). Both operands share the operand
  // type; use the result-less operand carrier from the operand types.
  const mir::MirOperand* conditionLeft = nullptr;
  const mir::MirOperand* conditionRight = nullptr;
  if (isLogicalCondition) {
    conditionLeft = &tempAssign.value.arithmeticValue().left;
    conditionRight = &tempAssign.value.arithmeticValue().right;
  } else {
    if (tempAssign.value.kind() != mir::MirRvalueKind::Comparison) { return zc::none; }
    conditionLeft = &tempAssign.value.comparisonValue().left;
    conditionRight = &tempAssign.value.comparisonValue().right;
  }
  auto operandCarrierFor = [&](const mir::MirOperand& operand) -> zc::Maybe<ValueType> {
    if (isLogicalCondition) {
      if (operand.kind() == mir::MirOperandKind::Constant) {
        return boolCarrierFor(operand.constantValue().type, semanticTypes);
      }
      return boolCarrierFor(operand.place().rootType(), semanticTypes);
    }
    if (operand.kind() == mir::MirOperandKind::Constant) {
      return integerCarrierFor(operand.constantValue().type, semanticTypes);
    }
    return integerCarrierFor(operand.place().rootType(), semanticTypes);
  };
  auto leftCarrier = operandCarrierFor(*conditionLeft);
  auto rightCarrier = operandCarrierFor(*conditionRight);

  // Enum destructure: the comparison operands are enum-typed (aggregate). The
  // left operand is a parameter place-use carrying the aggregate; the right
  // operand is a constant whose integer value is the variant discriminant.
  // Lower by extracting the tag (field 0) from the aggregate parameter and
  // comparing it with the discriminant constant. A tag temp local carries the
  // extracted value between the two entry-block statements.
  bool isEnumDestructure = false;
  uint32_t enumParamOrdinal = 0;
  zc::Maybe<Operand> enumTagConstant;
  auto tagCarrierMaybe = ValueType::integer(IntegerBitWidth::Bit32);
  if (tagCarrierMaybe == zc::none) { return zc::none; }
  const auto tagCarrier = ZC_REQUIRE_NONNULL(tagCarrierMaybe);
  if (leftCarrier == zc::none || rightCarrier == zc::none) {
    if (!isLogicalCondition && conditionLeft->kind() != mir::MirOperandKind::Constant &&
        conditionRight->kind() == mir::MirOperandKind::Constant) {
      auto enumCarrier = enumAggregateCarrierFor(aggregateTypes, conditionLeft->place().rootType(),
                                                 semanticTypes, function.resultType);
      if (enumCarrier != zc::none) {
        auto tagConst = lirOperandFor(*conditionRight, tagCarrier);
        if (tagConst != zc::none) {
          isEnumDestructure = true;
          enumParamOrdinal = conditionLeft->place().local().ordinal();
          enumTagConstant = zc::mv(tagConst);
        }
      }
    }
    if (!isEnumDestructure) { return zc::none; }
  }
  zc::Maybe<Operand> lirLeft;
  zc::Maybe<Operand> lirRight;
  if (!isEnumDestructure) {
    lirLeft = lirOperandFor(*conditionLeft, ZC_REQUIRE_NONNULL(leftCarrier));
    lirRight = lirOperandFor(*conditionRight, ZC_REQUIRE_NONNULL(rightCarrier));
  }
  if (!isEnumDestructure && (lirLeft == zc::none || lirRight == zc::none)) { return zc::none; }

  const auto& switchInt = entry.terminator.switchIntValue();
  if (switchInt.discriminant.kind() != mir::MirOperandKind::Copy ||
      switchInt.discriminant.place().local() != tempLocalDecl.id ||
      switchInt.discriminant.place().projections().size() != 0 || switchInt.arms.size() != 2 ||
      switchInt.arms[0].target != thenBlock->id || switchInt.arms[1].target != elseBlock->id ||
      switchInt.defaultTarget != elseBlock->id) {
    return zc::none;
  }

  // Lowers one arm-binary operand: an integer constant or a parameter
  // place-use. Both operands of an arm binary share the integer carrier.
  auto lowerArmBinaryOperand = [&](const mir::MirOperand& operand) -> zc::Maybe<Operand> {
    if (operand.kind() == mir::MirOperandKind::Constant) {
      auto carrier = integerCarrierFor(operand.constantValue().type, semanticTypes);
      if (carrier == zc::none) { return zc::none; }
      return lirOperandFor(operand, ZC_REQUIRE_NONNULL(carrier));
    }
    if (operand.place().projections().size() != 0) { return zc::none; }
    auto carrier = integerCarrierFor(operand.place().rootType(), semanticTypes);
    if (carrier == zc::none) { return zc::none; }
    return lirOperandFor(operand, ZC_REQUIRE_NONNULL(carrier));
  };

  // Each arm assigns the result (a constant, a parameter place-use, or a
  // binary operation) then jumps to the join.
  auto lowerArm = [&](const mir::MirBasicBlock& branch, zc::Vector<Statement>& out) -> bool {
    if (branch.statements.size() != 1 ||
        branch.statements[0].kind() != mir::MirStatementKind::Assign ||
        branch.terminator.kind() != mir::MirTerminatorKind::Goto ||
        branch.terminator.gotoValue().target != joinBlock->id) {
      return false;
    }
    const auto& assignment = branch.statements[0].assignmentValue();
    if (assignment.destination.local() != resultLocalDecl.id ||
        assignment.destination.projections().size() != 0) {
      return false;
    }
    if (assignment.value.kind() == mir::MirRvalueKind::Use) {
      const auto& operand = assignment.value.useValue().operand;
      if (operand.kind() == mir::MirOperandKind::Constant &&
          operand.constantValue().type != function.resultType) {
        return false;
      }
      if (operand.kind() != mir::MirOperandKind::Constant &&
          (operand.place().projections().size() != 0 ||
           operand.place().rootType() != function.resultType)) {
        return false;
      }
      auto lowered = lirOperandFor(operand, resultCarrierValue);
      if (lowered == zc::none) { return false; }
      out.add(Statement::assign(resultOrdinal, zc::mv(ZC_REQUIRE_NONNULL(lowered))));
      return true;
    }
    if (assignment.value.kind() == mir::MirRvalueKind::Arithmetic) {
      const auto& arithmetic = assignment.value.arithmeticValue();
      auto op = lirArithmeticOpFor(arithmetic, semanticTypes);
      if (op == zc::none || arithmetic.resultType != function.resultType) { return false; }
      auto left = lowerArmBinaryOperand(arithmetic.left);
      auto right = lowerArmBinaryOperand(arithmetic.right);
      if (left == zc::none || right == zc::none) { return false; }
      out.add(Statement::arithmetic(resultOrdinal, ZC_REQUIRE_NONNULL(op),
                                    zc::mv(ZC_REQUIRE_NONNULL(left)),
                                    zc::mv(ZC_REQUIRE_NONNULL(right))));
      return true;
    }
    if (assignment.value.kind() == mir::MirRvalueKind::Comparison) {
      const auto& comparison = assignment.value.comparisonValue();
      if (comparison.resultType != function.resultType) { return false; }
      auto left = lowerArmBinaryOperand(comparison.left);
      auto right = lowerArmBinaryOperand(comparison.right);
      if (left == zc::none || right == zc::none) { return false; }
      out.add(Statement::compare(resultOrdinal, lirComparisonOpFor(comparison, semanticTypes),
                                 zc::mv(ZC_REQUIRE_NONNULL(left)),
                                 zc::mv(ZC_REQUIRE_NONNULL(right))));
      return true;
    }
    if (assignment.value.kind() == mir::MirRvalueKind::ExtractField) {
      // Enum tuple-variant destructure: extract the payload at the positional
      // field index from the aggregate-typed scrutinee parameter.
      const auto& extract = assignment.value.extractFieldValue();
      if (extract.resultType != function.resultType) { return false; }
      if (extract.source.kind() == mir::MirOperandKind::Constant ||
          extract.source.place().projections().size() != 0) {
        return false;
      }
      const uint32_t sourceOrdinal = extract.source.place().local().ordinal();
      out.add(Statement::extractField(resultOrdinal, sourceOrdinal, extract.fieldIndex));
      return true;
    }
    return false;
  };
  zc::Vector<Statement> thenStatements;
  zc::Vector<Statement> elseStatements;
  if (!lowerArm(*thenBlock, thenStatements) || !lowerArm(*elseBlock, elseStatements)) {
    return zc::none;
  }

  // Join: no statements; Return(place-use result).
  if (joinBlock->statements.size() != 0 ||
      joinBlock->terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& returnValue = joinBlock->terminator.returnValue().value;
  if (returnValue == zc::none) { return zc::none; }
  bool returnsResult = false;
  ZC_IF_SOME(value, returnValue) {
    returnsResult = value.kind() != mir::MirOperandKind::Constant &&
                    value.place().local() == resultLocalDecl.id &&
                    value.place().projections().size() == 0;
  }
  if (!returnsResult) { return zc::none; }

  auto entryId = LirBlockId::fromOrdinal(1);
  auto thenId = LirBlockId::fromOrdinal(2);
  auto elseId = LirBlockId::fromOrdinal(3);
  auto joinId = LirBlockId::fromOrdinal(4);
  if (entryId == zc::none || thenId == zc::none || elseId == zc::none || joinId == zc::none) {
    return zc::none;
  }

  zc::Vector<BasicBlock> blocks;
  {
    zc::Vector<Statement> entryStatements;
    if (isEnumDestructure) {
      // Extract the tag (field 0) from the aggregate parameter, then compare
      // it with the discriminant constant to produce the bool condition.
      const uint32_t tagTempOrdinal = static_cast<uint32_t>(parameterCount + 3);
      entryStatements.add(Statement::extractField(tagTempOrdinal, enumParamOrdinal, 0));
      entryStatements.add(Statement::compare(
          tempOrdinal, lirComparisonOpFor(tempAssign.value.comparisonValue(), semanticTypes),
          Operand::localUse(tagTempOrdinal), zc::mv(ZC_REQUIRE_NONNULL(enumTagConstant))));
    } else if (isLogicalCondition) {
      auto op = lirArithmeticOpFor(tempAssign.value.arithmeticValue(), semanticTypes);
      if (op == zc::none) { return zc::none; }
      entryStatements.add(Statement::arithmetic(tempOrdinal, ZC_REQUIRE_NONNULL(op),
                                                zc::mv(ZC_REQUIRE_NONNULL(lirLeft)),
                                                zc::mv(ZC_REQUIRE_NONNULL(lirRight))));
    } else {
      entryStatements.add(Statement::compare(
          tempOrdinal, lirComparisonOpFor(tempAssign.value.comparisonValue(), semanticTypes),
          zc::mv(ZC_REQUIRE_NONNULL(lirLeft)), zc::mv(ZC_REQUIRE_NONNULL(lirRight))));
    }
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(entryId), zc::mv(entryStatements),
                          Terminator::condBranch(tempOrdinal, ZC_REQUIRE_NONNULL(thenId),
                                                 ZC_REQUIRE_NONNULL(elseId))));
  }
  blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(thenId), zc::mv(thenStatements),
                        Terminator::gotoBlock(ZC_REQUIRE_NONNULL(joinId))));
  blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(elseId), zc::mv(elseStatements),
                        Terminator::gotoBlock(ZC_REQUIRE_NONNULL(joinId))));
  {
    zc::Vector<Statement> none;
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(joinId), zc::mv(none),
                          Terminator::returnLocal(resultOrdinal)));
  }

  // Declare every parameter local plus the result and temp body locals.
  // Logical operator conditionals carry bool parameters; relational comparison
  // conditionals carry integer parameters; enum-destructure conditionals carry
  // an aggregate (tag + payload) scrutinee parameter.
  zc::Vector<Local> parameters;
  for (size_t i = 0; i < parameterCount; ++i) {
    zc::Maybe<ValueType> carrier;
    if (isEnumDestructure && function.locals[i].id.ordinal() == enumParamOrdinal) {
      carrier = enumAggregateCarrierFor(aggregateTypes, function.locals[i].type, semanticTypes,
                                        function.resultType);
    } else if (isLogicalCondition) {
      carrier = boolCarrierFor(function.locals[i].type, semanticTypes);
    } else {
      carrier = integerCarrierFor(function.locals[i].type, semanticTypes);
    }
    if (carrier == zc::none) { return zc::none; }
    parameters.add(Local(function.locals[i].id.ordinal(), ZC_REQUIRE_NONNULL(carrier)));
  }
  zc::Vector<Local> locals;
  locals.add(Local(resultOrdinal, resultCarrierValue));
  locals.add(Local(tempOrdinal, tempCarrierValue));
  if (isEnumDestructure) {
    // Tag temp for the extracted discriminant; ordinal follows the temp.
    const uint32_t tagTempOrdinal = static_cast<uint32_t>(parameterCount + 3);
    locals.add(Local(tagTempOrdinal, tagCarrier));
  }

  zc::Vector<Function> functions;
  functions.add(Function(function.owner, zc::heapString("zom.conditional_cmp"), resultCarrierValue,
                         zc::mv(parameters), zc::mv(locals), zc::mv(blocks)));
  return Module(zc::mv(aggregateTypes), zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerLeadingLocalConditionalReturn(
    const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes) {
  // K leading scalar UserLocal declarations sit between the parameter prefix
  // and the function result / bool comparison temporary. K may be zero: a
  // single-statement body whose return value is the conditional needs only
  // the result and temp locals, so two locals is the floor.
  if (function.kind != mir::MirFunctionKind::Function || function.sourceScopes.size() != 1 ||
      function.blocks.size() != 4 || function.locals.size() < 2) {
    return zc::none;
  }
  size_t parameterCount = 0;
  while (parameterCount < function.locals.size() &&
         function.locals[parameterCount].kind == mir::MirLocalKind::Parameter) {
    ++parameterCount;
  }
  if (parameterCount + 2 > function.locals.size()) return zc::none;
  const size_t leadingLocalCount = function.locals.size() - parameterCount - 2;
  const auto& resultLocalDecl = function.locals[parameterCount + leadingLocalCount];
  const auto& tempLocalDecl = function.locals[parameterCount + leadingLocalCount + 1];
  if (resultLocalDecl.kind != mir::MirLocalKind::FunctionResult ||
      resultLocalDecl.type != function.resultType ||
      tempLocalDecl.kind != mir::MirLocalKind::Temporary) {
    return zc::none;
  }
  for (size_t i = 0; i < parameterCount; ++i) {
    if (function.locals[i].kind != mir::MirLocalKind::Parameter) { return zc::none; }
  }
  for (size_t i = 0; i < leadingLocalCount; ++i) {
    if (function.locals[parameterCount + i].kind != mir::MirLocalKind::UserLocal) {
      return zc::none;
    }
  }

  auto resultCarrier = integerCarrierFor(function.resultType, semanticTypes);
  if (resultCarrier == zc::none) { return zc::none; }
  const auto resultCarrierValue = ZC_REQUIRE_NONNULL(resultCarrier);
  if (resultCarrierValue.kind() != ValueTypeKind::Integer ||
      resultCarrierValue.integerWidth() == IntegerBitWidth::Bit1) {
    return zc::none;
  }
  auto tempCarrier = boolCarrierFor(tempLocalDecl.type, semanticTypes);
  if (tempCarrier == zc::none) { return zc::none; }
  const auto tempCarrierValue = ZC_REQUIRE_NONNULL(tempCarrier);
  for (size_t i = 0; i < function.locals.size(); ++i) {
    if (i >= parameterCount && i < parameterCount + leadingLocalCount + 1) {
      auto carrier = integerCarrierFor(function.locals[i].type, semanticTypes);
      if (carrier == zc::none) {
        carrier = floatCarrierFor(function.locals[i].type, semanticTypes);
      }
      if (carrier == zc::none) { carrier = boolCarrierFor(function.locals[i].type, semanticTypes); }
      if (carrier == zc::none) { return zc::none; }
      // The result local must match the integer result carrier; leading
      // locals may differ (e.g. float comparison operands).
      if (i == parameterCount + leadingLocalCount &&
          ZC_REQUIRE_NONNULL(carrier) != resultCarrierValue) {
        return zc::none;
      }
    }
  }
  for (size_t i = 0; i < parameterCount; ++i) {
    auto carrier = integerCarrierFor(function.locals[i].type, semanticTypes);
    if (carrier == zc::none) { return zc::none; }
  }

  const uint32_t resultOrdinal = resultLocalDecl.id.ordinal();
  const uint32_t tempOrdinal = tempLocalDecl.id.ordinal();

  const auto& entry = function.blocks[0];
  const mir::MirBasicBlock* thenBlock = nullptr;
  const mir::MirBasicBlock* elseBlock = nullptr;
  const mir::MirBasicBlock* joinBlock = nullptr;
  if (!mir::resolveDiamondCfg(function, thenBlock, elseBlock, joinBlock)) { return zc::none; }

  // Entry: per leading local StorageLive plus initializing Assign (2K
  // statements), then StorageLive(result), StorageLive(temp),
  // Assign(temp = Comparison), SwitchInt(copy temp).
  if (entry.statements.size() != leadingLocalCount * 2 + 3 ||
      entry.terminator.kind() != mir::MirTerminatorKind::SwitchInt) {
    return zc::none;
  }
  zc::Vector<Statement> leadingInitializers;
  for (size_t i = 0; i < leadingLocalCount; ++i) {
    const auto& live = entry.statements[i * 2];
    const auto& assign = entry.statements[i * 2 + 1];
    const auto& localDecl = function.locals[parameterCount + i];
    if (live.kind() != mir::MirStatementKind::StorageLive || live.storageLocal() != localDecl.id ||
        assign.kind() != mir::MirStatementKind::Assign) {
      return zc::none;
    }
    const auto& assignment = assign.assignmentValue();
    if (assignment.destination.local() != localDecl.id ||
        assignment.destination.projections().size() != 0) {
      return zc::none;
    }
    // Resolve this leading local's own carrier. Integer locals share the
    // result carrier; float and bool locals carry their own format.
    auto localCarrier = integerCarrierFor(localDecl.type, semanticTypes);
    if (localCarrier == zc::none) { localCarrier = floatCarrierFor(localDecl.type, semanticTypes); }
    if (localCarrier == zc::none) { localCarrier = boolCarrierFor(localDecl.type, semanticTypes); }
    if (localCarrier == zc::none) { return zc::none; }
    const auto localCarrierValue = ZC_REQUIRE_NONNULL(localCarrier);
    if (assignment.value.kind() == mir::MirRvalueKind::Arithmetic) {
      const auto& arithmetic = assignment.value.arithmeticValue();
      auto op = lirArithmeticOpFor(arithmetic, semanticTypes);
      if (op == zc::none) { return zc::none; }
      auto lirLeft = lirOperandFor(arithmetic.left, localCarrierValue);
      auto lirRight = lirOperandFor(arithmetic.right, localCarrierValue);
      if (lirLeft == zc::none || lirRight == zc::none) { return zc::none; }
      leadingInitializers.add(Statement::arithmetic(localDecl.id.ordinal(), ZC_REQUIRE_NONNULL(op),
                                                    zc::mv(ZC_REQUIRE_NONNULL(lirLeft)),
                                                    zc::mv(ZC_REQUIRE_NONNULL(lirRight))));
    } else {
      if (assignment.value.kind() != mir::MirRvalueKind::Use) { return zc::none; }
      auto lowered = lirOperandFor(assignment.value.useValue().operand, localCarrierValue);
      if (lowered == zc::none) { return zc::none; }
      leadingInitializers.add(
          Statement::assign(localDecl.id.ordinal(), zc::mv(ZC_REQUIRE_NONNULL(lowered))));
    }
  }
  if (entry.statements[leadingLocalCount * 2].kind() != mir::MirStatementKind::StorageLive ||
      entry.statements[leadingLocalCount * 2].storageLocal() != resultLocalDecl.id ||
      entry.statements[leadingLocalCount * 2 + 1].kind() != mir::MirStatementKind::StorageLive ||
      entry.statements[leadingLocalCount * 2 + 1].storageLocal() != tempLocalDecl.id ||
      entry.statements[leadingLocalCount * 2 + 2].kind() != mir::MirStatementKind::Assign) {
    return zc::none;
  }
  const auto& tempAssign = entry.statements[leadingLocalCount * 2 + 2].assignmentValue();
  if (tempAssign.destination.local() != tempLocalDecl.id ||
      tempAssign.destination.projections().size() != 0 ||
      (tempAssign.value.kind() != mir::MirRvalueKind::Comparison &&
       tempAssign.value.kind() != mir::MirRvalueKind::Use)) {
    return zc::none;
  }
  const bool isBareCondition = tempAssign.value.kind() == mir::MirRvalueKind::Use;
  zc::Maybe<Operand> bareConditionOperand;
  const mir::MirComparisonRvalue* comparison = nullptr;
  zc::Maybe<Operand> lirLeft;
  zc::Maybe<Operand> lirRight;
  if (isBareCondition) {
    bareConditionOperand = lirOperandFor(tempAssign.value.useValue().operand, tempCarrierValue);
    if (bareConditionOperand == zc::none) { return zc::none; }
  } else {
    comparison = &tempAssign.value.comparisonValue();
    auto operandCarrierFor = [&](const mir::MirOperand& operand) -> zc::Maybe<ValueType> {
      if (operand.kind() == mir::MirOperandKind::Constant) {
        auto carrier = integerCarrierFor(operand.constantValue().type, semanticTypes);
        if (carrier != zc::none) { return carrier; }
        carrier = floatCarrierFor(operand.constantValue().type, semanticTypes);
        if (carrier != zc::none) { return carrier; }
        return boolCarrierFor(operand.constantValue().type, semanticTypes);
      }
      auto carrier = integerCarrierFor(operand.place().rootType(), semanticTypes);
      if (carrier != zc::none) { return carrier; }
      carrier = floatCarrierFor(operand.place().rootType(), semanticTypes);
      if (carrier != zc::none) { return carrier; }
      return boolCarrierFor(operand.place().rootType(), semanticTypes);
    };
    auto leftCarrier = operandCarrierFor(comparison->left);
    auto rightCarrier = operandCarrierFor(comparison->right);
    if (leftCarrier == zc::none || rightCarrier == zc::none) { return zc::none; }
    lirLeft = lirOperandFor(comparison->left, ZC_REQUIRE_NONNULL(leftCarrier));
    lirRight = lirOperandFor(comparison->right, ZC_REQUIRE_NONNULL(rightCarrier));
    if (lirLeft == zc::none || lirRight == zc::none) { return zc::none; }
  }

  const auto& switchInt = entry.terminator.switchIntValue();
  if (switchInt.discriminant.kind() != mir::MirOperandKind::Copy ||
      switchInt.discriminant.place().local() != tempLocalDecl.id ||
      switchInt.discriminant.place().projections().size() != 0 || switchInt.arms.size() != 2 ||
      switchInt.arms[0].target != thenBlock->id || switchInt.arms[1].target != elseBlock->id ||
      switchInt.defaultTarget != elseBlock->id) {
    return zc::none;
  }

  auto lowerArm = [&](const mir::MirBasicBlock& branch, zc::Vector<Statement>& out) -> bool {
    if (branch.statements.size() != 1 ||
        branch.statements[0].kind() != mir::MirStatementKind::Assign ||
        branch.terminator.kind() != mir::MirTerminatorKind::Goto ||
        branch.terminator.gotoValue().target != joinBlock->id) {
      return false;
    }
    const auto& assignment = branch.statements[0].assignmentValue();
    if (assignment.destination.local() != resultLocalDecl.id ||
        assignment.destination.projections().size() != 0) {
      return false;
    }
    // A binary arm evaluates an arithmetic or comparison rvalue over two leaf
    // operands (a constant or a leading-local place-use) straight into the
    // result local.
    if (assignment.value.kind() == mir::MirRvalueKind::Arithmetic ||
        assignment.value.kind() == mir::MirRvalueKind::Comparison) {
      const bool isArithmetic = assignment.value.kind() == mir::MirRvalueKind::Arithmetic;
      zc::Maybe<Operand> left;
      zc::Maybe<Operand> right;
      const mir::MirOperand& leftMir = isArithmetic ? assignment.value.arithmeticValue().left
                                                    : assignment.value.comparisonValue().left;
      const mir::MirOperand& rightMir = isArithmetic ? assignment.value.arithmeticValue().right
                                                     : assignment.value.comparisonValue().right;
      auto operandCarrierFor = [&](const mir::MirOperand& operand) -> zc::Maybe<ValueType> {
        if (operand.kind() == mir::MirOperandKind::Constant) {
          auto carrier = integerCarrierFor(operand.constantValue().type, semanticTypes);
          if (carrier != zc::none) { return carrier; }
          return boolCarrierFor(operand.constantValue().type, semanticTypes);
        }
        const auto localOrdinal = operand.place().local().ordinal();
        bool isLeadingLocal = false;
        for (size_t i = 0; i < leadingLocalCount; ++i) {
          if (function.locals[parameterCount + i].id.ordinal() == localOrdinal) {
            isLeadingLocal = true;
            break;
          }
        }
        if (!isLeadingLocal || operand.place().projections().size() != 0) { return zc::none; }
        return integerCarrierFor(operand.place().rootType(), semanticTypes);
      };
      auto leftCarrier = operandCarrierFor(leftMir);
      auto rightCarrier = operandCarrierFor(rightMir);
      if (leftCarrier == zc::none || rightCarrier == zc::none ||
          ZC_REQUIRE_NONNULL(leftCarrier) != ZC_REQUIRE_NONNULL(rightCarrier)) {
        return false;
      }
      left = lirOperandFor(leftMir, ZC_REQUIRE_NONNULL(leftCarrier));
      right = lirOperandFor(rightMir, ZC_REQUIRE_NONNULL(rightCarrier));
      if (left == zc::none || right == zc::none) { return false; }
      if (isArithmetic) {
        auto op = lirArithmeticOpFor(assignment.value.arithmeticValue(), semanticTypes);
        if (op == zc::none) { return false; }
        out.add(Statement::arithmetic(resultOrdinal, ZC_REQUIRE_NONNULL(op),
                                      zc::mv(ZC_REQUIRE_NONNULL(left)),
                                      zc::mv(ZC_REQUIRE_NONNULL(right))));
      } else {
        out.add(Statement::compare(
            resultOrdinal, lirComparisonOpFor(assignment.value.comparisonValue(), semanticTypes),
            zc::mv(ZC_REQUIRE_NONNULL(left)), zc::mv(ZC_REQUIRE_NONNULL(right))));
      }
      return true;
    }
    if (assignment.value.kind() != mir::MirRvalueKind::Use) { return false; }
    const auto& operand = assignment.value.useValue().operand;
    if (operand.kind() == mir::MirOperandKind::Constant) {
      if (operand.constantValue().type != function.resultType) { return false; }
    } else {
      // Local-reference arm: the operand is a place-use of a leading user
      // local. The place must reference one of the leading locals so the
      // value is live at the arm block.
      const auto localOrdinal = operand.place().local().ordinal();
      bool isLeadingLocal = false;
      for (size_t i = 0; i < leadingLocalCount; ++i) {
        if (function.locals[parameterCount + i].id.ordinal() == localOrdinal) {
          isLeadingLocal = true;
          break;
        }
      }
      if (!isLeadingLocal || operand.place().projections().size() != 0 ||
          operand.place().rootType() != function.resultType ||
          operand.place().resultType() != function.resultType) {
        return false;
      }
    }
    auto lowered = lirOperandFor(operand, resultCarrierValue);
    if (lowered == zc::none) { return false; }
    out.add(Statement::assign(resultOrdinal, zc::mv(ZC_REQUIRE_NONNULL(lowered))));
    return true;
  };
  zc::Vector<Statement> thenStatements;
  zc::Vector<Statement> elseStatements;
  if (!lowerArm(*thenBlock, thenStatements) || !lowerArm(*elseBlock, elseStatements)) {
    return zc::none;
  }

  if (joinBlock->statements.size() != 0 ||
      joinBlock->terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& returnValue = joinBlock->terminator.returnValue().value;
  if (returnValue == zc::none) { return zc::none; }
  bool returnsResult = false;
  ZC_IF_SOME(value, returnValue) {
    returnsResult = value.kind() != mir::MirOperandKind::Constant &&
                    value.place().local() == resultLocalDecl.id &&
                    value.place().projections().size() == 0;
  }
  if (!returnsResult) { return zc::none; }

  auto entryId = LirBlockId::fromOrdinal(1);
  auto thenId = LirBlockId::fromOrdinal(2);
  auto elseId = LirBlockId::fromOrdinal(3);
  auto joinId = LirBlockId::fromOrdinal(4);
  if (entryId == zc::none || thenId == zc::none || elseId == zc::none || joinId == zc::none) {
    return zc::none;
  }

  zc::Vector<BasicBlock> blocks;
  {
    zc::Vector<Statement> entryStatements;
    for (size_t i = 0; i < leadingLocalCount; ++i) {
      entryStatements.add(zc::mv(leadingInitializers[i]));
    }
    if (isBareCondition) {
      entryStatements.add(
          Statement::assign(tempOrdinal, zc::mv(ZC_REQUIRE_NONNULL(bareConditionOperand))));
    } else {
      entryStatements.add(Statement::compare(
          tempOrdinal, lirComparisonOpFor(*comparison, semanticTypes),
          zc::mv(ZC_REQUIRE_NONNULL(lirLeft)), zc::mv(ZC_REQUIRE_NONNULL(lirRight))));
    }
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(entryId), zc::mv(entryStatements),
                          Terminator::condBranch(tempOrdinal, ZC_REQUIRE_NONNULL(thenId),
                                                 ZC_REQUIRE_NONNULL(elseId))));
  }
  blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(thenId), zc::mv(thenStatements),
                        Terminator::gotoBlock(ZC_REQUIRE_NONNULL(joinId))));
  blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(elseId), zc::mv(elseStatements),
                        Terminator::gotoBlock(ZC_REQUIRE_NONNULL(joinId))));
  {
    zc::Vector<Statement> none;
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(joinId), zc::mv(none),
                          Terminator::returnLocal(resultOrdinal)));
  }

  zc::Vector<Local> parameters;
  for (size_t i = 0; i < parameterCount; ++i) {
    parameters.add(
        Local(function.locals[i].id.ordinal(),
              ZC_REQUIRE_NONNULL(integerCarrierFor(function.locals[i].type, semanticTypes))));
  }
  zc::Vector<Local> locals;
  for (size_t i = 0; i < leadingLocalCount; ++i) {
    auto carrier = integerCarrierFor(function.locals[parameterCount + i].type, semanticTypes);
    if (carrier == zc::none) {
      carrier = floatCarrierFor(function.locals[parameterCount + i].type, semanticTypes);
    }
    if (carrier == zc::none) {
      carrier = boolCarrierFor(function.locals[parameterCount + i].type, semanticTypes);
    }
    locals.add(
        Local(function.locals[parameterCount + i].id.ordinal(), ZC_REQUIRE_NONNULL(carrier)));
  }
  locals.add(Local(resultOrdinal, resultCarrierValue));
  locals.add(Local(tempOrdinal, tempCarrierValue));

  // The runtime `_start` calls the reserved `zom.module_init` symbol, so a
  // no-argument body takes that name and folds into the entry contract. A
  // parameterized body keeps a descriptive symbol and is driven through the
  // host entry path instead.
  zc::String symbol =
      zc::heapString(parameterCount == 0 ? "zom.module_init" : "zom.conditional_local_cmp");
  zc::Vector<Function> functions;
  functions.add(Function(function.owner, zc::mv(symbol), resultCarrierValue, zc::mv(parameters),
                         zc::mv(locals), zc::mv(blocks)));
  return Module(zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerTernaryLocalReturn(
    const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes) {
  // K leading scalar UserLocal declarations sit between the parameter prefix
  // and the ternary result UserLocal. A bool-literal condition adds one
  // Temporary local after the user locals. The shape needs at least the
  // ternary local itself, so one local is the floor.
  if (function.kind != mir::MirFunctionKind::Function || function.sourceScopes.size() != 1 ||
      function.blocks.size() != 4 || function.locals.size() < 2) {
    return zc::none;
  }
  size_t parameterCount = 0;
  while (parameterCount < function.locals.size() &&
         function.locals[parameterCount].kind == mir::MirLocalKind::Parameter) {
    ++parameterCount;
  }
  if (parameterCount >= function.locals.size()) return zc::none;
  // The last local may be a Temporary (bool-literal condition). The ternary
  // result is the last UserLocal before it.
  const bool hasConditionTemp =
      function.locals[function.locals.size() - 1].kind == mir::MirLocalKind::Temporary;
  const size_t userLocalCount =
      function.locals.size() - parameterCount - (hasConditionTemp ? 1 : 0);
  if (userLocalCount < 1) return zc::none;
  const size_t leadingLocalCount = userLocalCount - 1;
  const auto& ternaryLocalDecl = function.locals[parameterCount + leadingLocalCount];
  if (ternaryLocalDecl.kind != mir::MirLocalKind::UserLocal ||
      ternaryLocalDecl.type != function.resultType) {
    return zc::none;
  }
  for (size_t i = 0; i < leadingLocalCount; ++i) {
    if (function.locals[parameterCount + i].kind != mir::MirLocalKind::UserLocal) {
      return zc::none;
    }
  }
  const mir::MirLocalDeclaration* conditionTempDecl = nullptr;
  if (hasConditionTemp) { conditionTempDecl = &function.locals[function.locals.size() - 1]; }

  auto resultCarrier = integerCarrierFor(function.resultType, semanticTypes);
  if (resultCarrier == zc::none) { return zc::none; }
  const auto resultCarrierValue = ZC_REQUIRE_NONNULL(resultCarrier);
  if (resultCarrierValue.kind() != ValueTypeKind::Integer ||
      resultCarrierValue.integerWidth() == IntegerBitWidth::Bit1) {
    return zc::none;
  }

  const uint32_t ternaryOrdinal = ternaryLocalDecl.id.ordinal();

  const auto& entry = function.blocks[0];
  const mir::MirBasicBlock* thenBlock = nullptr;
  const mir::MirBasicBlock* elseBlock = nullptr;
  const mir::MirBasicBlock* joinBlock = nullptr;
  if (!mir::resolveDiamondCfg(function, thenBlock, elseBlock, joinBlock)) { return zc::none; }

  // Entry: per leading local StorageLive plus initializing Assign (2K
  // statements), then StorageLive(ternary), then optionally
  // StorageLive(temp) + Assign(temp = boolLiteral), then SwitchInt.
  const size_t expectedEntryStatements = leadingLocalCount * 2 + 1 + (hasConditionTemp ? 2 : 0);
  if (entry.statements.size() != expectedEntryStatements ||
      entry.terminator.kind() != mir::MirTerminatorKind::SwitchInt) {
    return zc::none;
  }
  zc::Vector<Operand> leadingInitializers;
  for (size_t i = 0; i < leadingLocalCount; ++i) {
    const auto& live = entry.statements[i * 2];
    const auto& assign = entry.statements[i * 2 + 1];
    const auto& localDecl = function.locals[parameterCount + i];
    if (live.kind() != mir::MirStatementKind::StorageLive || live.storageLocal() != localDecl.id ||
        assign.kind() != mir::MirStatementKind::Assign) {
      return zc::none;
    }
    const auto& assignment = assign.assignmentValue();
    if (assignment.destination.local() != localDecl.id ||
        assignment.destination.projections().size() != 0 ||
        assignment.value.kind() != mir::MirRvalueKind::Use) {
      return zc::none;
    }
    auto localCarrier = integerCarrierFor(localDecl.type, semanticTypes);
    if (localCarrier == zc::none) { localCarrier = boolCarrierFor(localDecl.type, semanticTypes); }
    if (localCarrier == zc::none) { return zc::none; }
    auto lowered =
        lirOperandFor(assignment.value.useValue().operand, ZC_REQUIRE_NONNULL(localCarrier));
    if (lowered == zc::none) { return zc::none; }
    leadingInitializers.add(zc::mv(ZC_REQUIRE_NONNULL(lowered)));
  }
  if (entry.statements[leadingLocalCount * 2].kind() != mir::MirStatementKind::StorageLive ||
      entry.statements[leadingLocalCount * 2].storageLocal() != ternaryLocalDecl.id) {
    return zc::none;
  }
  // A bool-literal condition adds StorageLive(temp) + Assign(temp = literal).
  // An RFC 0055 conditional-local-write diamond instead initializes the temp
  // with a foldable scalar Comparison (`1 < 2`); the entry then emits one
  // Compare statement.
  zc::Maybe<Operand> conditionTempInitializer;
  zc::Maybe<ComparisonOp> conditionComparisonOp;
  zc::Maybe<Operand> conditionComparisonLeft;
  zc::Maybe<Operand> conditionComparisonRight;
  if (hasConditionTemp) {
    const auto& tempLive = entry.statements[leadingLocalCount * 2 + 1];
    const auto& tempAssign = entry.statements[leadingLocalCount * 2 + 2];
    if (tempLive.kind() != mir::MirStatementKind::StorageLive ||
        tempLive.storageLocal() != conditionTempDecl->id ||
        tempAssign.kind() != mir::MirStatementKind::Assign) {
      return zc::none;
    }
    const auto& assignment = tempAssign.assignmentValue();
    if (assignment.destination.local() != conditionTempDecl->id ||
        assignment.destination.projections().size() != 0) {
      return zc::none;
    }
    auto tempCarrier = boolCarrierFor(conditionTempDecl->type, semanticTypes);
    if (tempCarrier == zc::none) { return zc::none; }
    if (assignment.value.kind() == mir::MirRvalueKind::Use) {
      auto lowered =
          lirOperandFor(assignment.value.useValue().operand, ZC_REQUIRE_NONNULL(tempCarrier));
      if (lowered == zc::none) { return zc::none; }
      conditionTempInitializer = zc::mv(lowered);
    } else if (assignment.value.kind() == mir::MirRvalueKind::Comparison) {
      const auto& comparison = assignment.value.comparisonValue();
      if (comparison.resultType != conditionTempDecl->type) { return zc::none; }
      // Integer scalar operands only: a constant or a projection-free place
      // use, both sharing one non-Bit1 integer carrier. A bool/float/aggregate
      // operand or a projected place stays fail-closed.
      auto comparisonCarrierFor = [&](const mir::MirOperand& operand) -> zc::Maybe<ValueType> {
        if (operand.kind() == mir::MirOperandKind::Constant) {
          auto carrier = integerCarrierFor(operand.constantValue().type, semanticTypes);
          if (carrier == zc::none) return zc::none;
          if (ZC_REQUIRE_NONNULL(carrier).kind() != ValueTypeKind::Integer ||
              ZC_REQUIRE_NONNULL(carrier).integerWidth() == IntegerBitWidth::Bit1) {
            return zc::none;
          }
          return carrier;
        }
        if (operand.place().projections().size() != 0) { return zc::none; }
        auto carrier = integerCarrierFor(operand.place().resultType(), semanticTypes);
        if (carrier == zc::none) return zc::none;
        if (ZC_REQUIRE_NONNULL(carrier).kind() != ValueTypeKind::Integer ||
            ZC_REQUIRE_NONNULL(carrier).integerWidth() == IntegerBitWidth::Bit1) {
          return zc::none;
        }
        return carrier;
      };
      auto leftCarrier = comparisonCarrierFor(comparison.left);
      auto rightCarrier = comparisonCarrierFor(comparison.right);
      if (leftCarrier == zc::none || rightCarrier == zc::none ||
          ZC_REQUIRE_NONNULL(leftCarrier) != ZC_REQUIRE_NONNULL(rightCarrier)) {
        return zc::none;
      }
      const ValueType comparisonCarrier = ZC_REQUIRE_NONNULL(leftCarrier);
      auto loweredLeft = lirOperandFor(comparison.left, comparisonCarrier);
      auto loweredRight = lirOperandFor(comparison.right, comparisonCarrier);
      if (loweredLeft == zc::none || loweredRight == zc::none) { return zc::none; }
      conditionComparisonOp = lirComparisonOpFor(comparison, semanticTypes);
      conditionComparisonLeft = zc::mv(loweredLeft);
      conditionComparisonRight = zc::mv(loweredRight);
    } else {
      return zc::none;
    }
  }

  const auto& switchInt = entry.terminator.switchIntValue();
  if (switchInt.discriminant.kind() != mir::MirOperandKind::Copy ||
      switchInt.discriminant.place().projections().size() != 0 || switchInt.arms.size() != 2 ||
      switchInt.arms[0].target != thenBlock->id || switchInt.arms[1].target != elseBlock->id ||
      switchInt.defaultTarget != elseBlock->id) {
    return zc::none;
  }
  // The discriminant is a bool temporary, parameter, or earlier leading local.
  const uint32_t conditionOrdinal = switchInt.discriminant.place().local().ordinal();
  bool conditionIsBool = false;
  for (size_t i = 0; i < function.locals.size(); ++i) {
    if (function.locals[i].id.ordinal() == conditionOrdinal) {
      if (i == parameterCount + leadingLocalCount) return zc::none;
      auto carrier = boolCarrierFor(function.locals[i].type, semanticTypes);
      if (carrier == zc::none) { return zc::none; }
      conditionIsBool = true;
      break;
    }
  }
  if (!conditionIsBool) { return zc::none; }

  auto lowerArm = [&](const mir::MirBasicBlock& branch, zc::Vector<Statement>& out) -> bool {
    if (branch.statements.size() != 1 ||
        branch.statements[0].kind() != mir::MirStatementKind::Assign ||
        branch.terminator.kind() != mir::MirTerminatorKind::Goto ||
        branch.terminator.gotoValue().target != joinBlock->id) {
      return false;
    }
    const auto& assignment = branch.statements[0].assignmentValue();
    if (assignment.destination.local() != ternaryLocalDecl.id ||
        assignment.destination.projections().size() != 0 ||
        assignment.value.kind() != mir::MirRvalueKind::Use ||
        assignment.initialization != mir::MirInitializationKind::Initialize) {
      return false;
    }
    const auto& operand = assignment.value.useValue().operand;
    if (operand.kind() != mir::MirOperandKind::Constant ||
        operand.constantValue().type != function.resultType) {
      return false;
    }
    auto lowered = lirOperandFor(operand, resultCarrierValue);
    if (lowered == zc::none) { return false; }
    out.add(Statement::assign(ternaryOrdinal, zc::mv(ZC_REQUIRE_NONNULL(lowered))));
    return true;
  };
  zc::Vector<Statement> thenStatements;
  zc::Vector<Statement> elseStatements;
  if (!lowerArm(*thenBlock, thenStatements) || !lowerArm(*elseBlock, elseStatements)) {
    return zc::none;
  }

  if (joinBlock->statements.size() != 0 ||
      joinBlock->terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& returnValue = joinBlock->terminator.returnValue().value;
  if (returnValue == zc::none) { return zc::none; }
  bool returnsTernary = false;
  ZC_IF_SOME(value, returnValue) {
    returnsTernary = value.kind() != mir::MirOperandKind::Constant &&
                     value.place().local() == ternaryLocalDecl.id &&
                     value.place().projections().size() == 0;
  }
  if (!returnsTernary) { return zc::none; }

  auto entryId = LirBlockId::fromOrdinal(1);
  auto thenId = LirBlockId::fromOrdinal(2);
  auto elseId = LirBlockId::fromOrdinal(3);
  auto joinId = LirBlockId::fromOrdinal(4);
  if (entryId == zc::none || thenId == zc::none || elseId == zc::none || joinId == zc::none) {
    return zc::none;
  }

  zc::Vector<BasicBlock> blocks;
  {
    zc::Vector<Statement> entryStatements;
    for (size_t i = 0; i < leadingLocalCount; ++i) {
      entryStatements.add(Statement::assign(function.locals[parameterCount + i].id.ordinal(),
                                            zc::mv(leadingInitializers[i])));
    }
    if (hasConditionTemp) {
      if (conditionComparisonOp != zc::none) {
        entryStatements.add(Statement::compare(
            conditionTempDecl->id.ordinal(), ZC_REQUIRE_NONNULL(conditionComparisonOp),
            zc::mv(ZC_REQUIRE_NONNULL(conditionComparisonLeft)),
            zc::mv(ZC_REQUIRE_NONNULL(conditionComparisonRight))));
      } else {
        entryStatements.add(Statement::assign(
            conditionTempDecl->id.ordinal(), zc::mv(ZC_REQUIRE_NONNULL(conditionTempInitializer))));
      }
    }
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(entryId), zc::mv(entryStatements),
                          Terminator::condBranch(conditionOrdinal, ZC_REQUIRE_NONNULL(thenId),
                                                 ZC_REQUIRE_NONNULL(elseId))));
  }
  blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(thenId), zc::mv(thenStatements),
                        Terminator::gotoBlock(ZC_REQUIRE_NONNULL(joinId))));
  blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(elseId), zc::mv(elseStatements),
                        Terminator::gotoBlock(ZC_REQUIRE_NONNULL(joinId))));
  {
    zc::Vector<Statement> none;
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(joinId), zc::mv(none),
                          Terminator::returnLocal(ternaryOrdinal)));
  }

  zc::Vector<Local> parameters;
  for (size_t i = 0; i < parameterCount; ++i) {
    const auto& parameterLocal = function.locals[i];
    zc::Maybe<ValueType> carrier = boolCarrierFor(parameterLocal.type, semanticTypes);
    if (carrier == zc::none) { carrier = integerCarrierFor(parameterLocal.type, semanticTypes); }
    if (carrier == zc::none) { return zc::none; }
    parameters.add(Local(parameterLocal.id.ordinal(), ZC_REQUIRE_NONNULL(carrier)));
  }
  zc::Vector<Local> locals;
  for (size_t i = 0; i < leadingLocalCount; ++i) {
    const auto& localDecl = function.locals[parameterCount + i];
    zc::Maybe<ValueType> carrier = integerCarrierFor(localDecl.type, semanticTypes);
    if (carrier == zc::none) { carrier = boolCarrierFor(localDecl.type, semanticTypes); }
    if (carrier == zc::none) { return zc::none; }
    locals.add(Local(localDecl.id.ordinal(), ZC_REQUIRE_NONNULL(carrier)));
  }
  locals.add(Local(ternaryOrdinal, resultCarrierValue));
  if (hasConditionTemp) {
    auto tempCarrier = boolCarrierFor(conditionTempDecl->type, semanticTypes);
    if (tempCarrier == zc::none) { return zc::none; }
    locals.add(Local(conditionTempDecl->id.ordinal(), ZC_REQUIRE_NONNULL(tempCarrier)));
  }

  // The runtime `_start` calls the reserved `zom.module_init` symbol, so a
  // no-argument body takes that name and folds into the entry contract. A
  // parameterized body keeps a descriptive symbol and is driven through the
  // host entry path instead.
  zc::String symbol = zc::heapString(parameterCount == 0 ? "zom.module_init" : "zom.ternary");
  zc::Vector<Function> functions;
  functions.add(Function(function.owner, zc::mv(symbol), resultCarrierValue, zc::mv(parameters),
                         zc::mv(locals), zc::mv(blocks)));
  return Module(zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerArithmeticReturn(
    const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes) {
  // Admit only the verified one-block arithmetic shape: a leading run of
  // integer parameter locals followed by one or more body locals, each brought
  // to life by StorageLive plus an initializing Assign of a Use or Arithmetic
  // rvalue, and a place-copy return of the last local. Every carrier is one
  // equal integer width (Bit1 admitted for bool carriers).
  if (function.kind != mir::MirFunctionKind::Function || function.sourceScopes.size() != 1 ||
      function.blocks.size() != 1 || function.locals.size() < 1) {
    return zc::none;
  }

  size_t parameterCount = 0;
  while (parameterCount < function.locals.size() &&
         function.locals[parameterCount].kind == mir::MirLocalKind::Parameter) {
    ++parameterCount;
  }
  const size_t bodyLocalCount = function.locals.size() - parameterCount;
  if (bodyLocalCount == 0) { return zc::none; }
  for (size_t i = parameterCount; i < function.locals.size(); ++i) {
    const auto kind = function.locals[i].kind;
    if (kind != mir::MirLocalKind::UserLocal && kind != mir::MirLocalKind::Temporary &&
        kind != mir::MirLocalKind::FunctionResult) {
      return zc::none;
    }
  }

  auto resultCarrier = integerCarrierFor(function.resultType, semanticTypes);
  if (resultCarrier == zc::none) {
    resultCarrier = boolCarrierFor(function.resultType, semanticTypes);
  }
  if (resultCarrier == zc::none) {
    resultCarrier = enumCarrierFor(function.resultType, semanticTypes);
  }
  if (resultCarrier == zc::none) {
    resultCarrier = floatCarrierFor(function.resultType, semanticTypes);
  }
  if (resultCarrier == zc::none) { return zc::none; }
  const auto resultCarrierValue = ZC_REQUIRE_NONNULL(resultCarrier);
  for (const auto& local : function.locals) {
    auto carrier = integerCarrierFor(local.type, semanticTypes);
    if (carrier == zc::none) { carrier = boolCarrierFor(local.type, semanticTypes); }
    if (carrier == zc::none) { carrier = enumCarrierFor(local.type, semanticTypes); }
    if (carrier == zc::none) { carrier = floatCarrierFor(local.type, semanticTypes); }
    if (carrier == zc::none || ZC_REQUIRE_NONNULL(carrier) != resultCarrierValue) {
      return zc::none;
    }
  }

  const auto& block = function.blocks[0];
  // Count Overwrite assigns (increment writes) so the statement count check
  // admits the extra arithmetic assigns they contribute.
  size_t overwriteCount = 0;
  for (const auto& stmt : block.statements) {
    if (stmt.kind() == mir::MirStatementKind::Assign &&
        stmt.assignmentValue().initialization == mir::MirInitializationKind::Overwrite) {
      ++overwriteCount;
    }
  }
  if (block.statements.size() != bodyLocalCount * 2 + overwriteCount) { return zc::none; }

  auto leafOperand = [&](const mir::MirOperand& operand) -> zc::Maybe<Operand> {
    if (operand.kind() == mir::MirOperandKind::Constant) {
      return lirOperandFor(operand, resultCarrierValue);
    }
    if (operand.place().projections().size() != 0) { return zc::none; }
    const uint32_t ordinal = operand.place().local().ordinal();
    bool declared = false;
    for (const auto& local : function.locals) {
      if (local.id.ordinal() == ordinal) {
        declared = true;
        break;
      }
    }
    if (!declared) { return zc::none; }
    return Operand::localUse(ordinal);
  };

  zc::Vector<Statement> statements;
  size_t cursor = 0;
  for (size_t j = 0; j < bodyLocalCount; ++j) {
    const auto& localDecl = function.locals[parameterCount + j];
    // Lower any Overwrite assigns (increment writes) that precede this local's
    // StorageLive + Initialize pair.
    while (cursor < block.statements.size()) {
      const auto& stmt = block.statements[cursor];
      if (stmt.kind() != mir::MirStatementKind::Assign ||
          stmt.assignmentValue().initialization != mir::MirInitializationKind::Overwrite) {
        break;
      }
      const auto& overwrite = stmt.assignmentValue();
      if (overwrite.destination.projections().size() != 0 ||
          overwrite.value.kind() != mir::MirRvalueKind::Arithmetic) {
        return zc::none;
      }
      const auto& arithmetic = overwrite.value.arithmeticValue();
      auto op = lirArithmeticOpFor(arithmetic, semanticTypes);
      if (op == zc::none) { return zc::none; }
      if (arithmetic.resultType != overwrite.destination.rootType()) { return zc::none; }
      auto left = leafOperand(arithmetic.left);
      auto right = leafOperand(arithmetic.right);
      if (left == zc::none || right == zc::none) { return zc::none; }
      statements.add(Statement::arithmetic(overwrite.destination.local().ordinal(),
                                           ZC_REQUIRE_NONNULL(op), zc::mv(ZC_REQUIRE_NONNULL(left)),
                                           zc::mv(ZC_REQUIRE_NONNULL(right))));
      ++cursor;
    }
    const auto& liveStatement = block.statements[cursor];
    const auto& assignStatement = block.statements[cursor + 1];
    cursor += 2;
    if (liveStatement.kind() != mir::MirStatementKind::StorageLive ||
        liveStatement.storageLocal() != localDecl.id ||
        assignStatement.kind() != mir::MirStatementKind::Assign) {
      return zc::none;
    }
    const auto& assignment = assignStatement.assignmentValue();
    if (assignment.destination.local() != localDecl.id ||
        assignment.destination.projections().size() != 0 ||
        assignment.initialization != mir::MirInitializationKind::Initialize) {
      return zc::none;
    }
    const uint32_t destinationOrdinal = localDecl.id.ordinal();
    if (assignment.value.kind() == mir::MirRvalueKind::Use) {
      auto lowered = leafOperand(assignment.value.useValue().operand);
      if (lowered == zc::none) { return zc::none; }
      statements.add(Statement::assign(destinationOrdinal, zc::mv(ZC_REQUIRE_NONNULL(lowered))));
    } else if (assignment.value.kind() == mir::MirRvalueKind::Arithmetic) {
      const auto& arithmetic = assignment.value.arithmeticValue();
      auto op = lirArithmeticOpFor(arithmetic, semanticTypes);
      if (op == zc::none) { return zc::none; }
      if (arithmetic.resultType != localDecl.type) { return zc::none; }
      auto left = leafOperand(arithmetic.left);
      auto right = leafOperand(arithmetic.right);
      if (left == zc::none || right == zc::none) { return zc::none; }
      statements.add(Statement::arithmetic(destinationOrdinal, ZC_REQUIRE_NONNULL(op),
                                           zc::mv(ZC_REQUIRE_NONNULL(left)),
                                           zc::mv(ZC_REQUIRE_NONNULL(right))));
    } else if (assignment.value.kind() == mir::MirRvalueKind::Comparison) {
      const auto& comparison = assignment.value.comparisonValue();
      auto op = lirComparisonOpFor(comparison, semanticTypes);
      if (comparison.resultType != localDecl.type) { return zc::none; }
      auto left = leafOperand(comparison.left);
      auto right = leafOperand(comparison.right);
      if (left == zc::none || right == zc::none) { return zc::none; }
      statements.add(Statement::compare(destinationOrdinal, op, zc::mv(ZC_REQUIRE_NONNULL(left)),
                                        zc::mv(ZC_REQUIRE_NONNULL(right))));
    } else {
      return zc::none;
    }
  }
  // Lower any trailing Overwrite assigns (increment writes that follow the last
  // Initialize pair, as in `mut x = 41; ++x; return x;`).
  while (cursor < block.statements.size()) {
    const auto& stmt = block.statements[cursor];
    if (stmt.kind() != mir::MirStatementKind::Assign ||
        stmt.assignmentValue().initialization != mir::MirInitializationKind::Overwrite) {
      return zc::none;
    }
    const auto& overwrite = stmt.assignmentValue();
    if (overwrite.destination.projections().size() != 0 ||
        overwrite.value.kind() != mir::MirRvalueKind::Arithmetic) {
      return zc::none;
    }
    const auto& arithmetic = overwrite.value.arithmeticValue();
    auto op = lirArithmeticOpFor(arithmetic, semanticTypes);
    if (op == zc::none) { return zc::none; }
    if (arithmetic.resultType != overwrite.destination.rootType()) { return zc::none; }
    auto left = leafOperand(arithmetic.left);
    auto right = leafOperand(arithmetic.right);
    if (left == zc::none || right == zc::none) { return zc::none; }
    statements.add(Statement::arithmetic(overwrite.destination.local().ordinal(),
                                         ZC_REQUIRE_NONNULL(op), zc::mv(ZC_REQUIRE_NONNULL(left)),
                                         zc::mv(ZC_REQUIRE_NONNULL(right))));
    ++cursor;
  }

  if (block.terminator.kind() != mir::MirTerminatorKind::Return) { return zc::none; }
  const auto& returnValue = block.terminator.returnValue().value;
  const auto& lastLocalDecl = function.locals[function.locals.size() - 1];
  if (returnValue == zc::none) { return zc::none; }
  bool returnsLastLocal = false;
  ZC_IF_SOME(value, returnValue) {
    returnsLastLocal = value.kind() != mir::MirOperandKind::Constant &&
                       value.place().local() == lastLocalDecl.id &&
                       value.place().projections().size() == 0;
  }
  if (!returnsLastLocal) { return zc::none; }

  auto entryId = LirBlockId::fromOrdinal(1);
  if (entryId == zc::none) { return zc::none; }
  zc::Vector<BasicBlock> blocks;
  blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(entryId), zc::mv(statements),
                        Terminator::returnLocal(lastLocalDecl.id.ordinal())));

  zc::Vector<Local> parameters;
  for (size_t i = 0; i < parameterCount; ++i) {
    parameters.add(Local(function.locals[i].id.ordinal(), resultCarrierValue));
  }
  zc::Vector<Local> locals;
  for (size_t i = parameterCount; i < function.locals.size(); ++i) {
    locals.add(Local(function.locals[i].id.ordinal(), resultCarrierValue));
  }

  // A parameter-free arithmetic body folds to the reserved no-argument
  // `zom.module_init` entry the runtime `_start` calls; a parameterized body
  // keeps an index-independent reserved symbol and stays object-only.
  zc::String symbol = zc::heapString(parameterCount == 0 ? "zom.module_init" : "zom.arithmetic");
  zc::Vector<Function> functions;
  functions.add(Function(function.owner, zc::mv(symbol), resultCarrierValue, zc::mv(parameters),
                         zc::mv(locals), zc::mv(blocks)));
  return Module(zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerScalarLocalOverwriteReturn(
    const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes) {
  // Admit only the verified one-block local-write shape: a leading run of
  // integer parameter locals followed by exactly one user local, brought to
  // life by StorageLive plus an initializing Assign of either a constant or a
  // projection-free copy/move of a parameter local (the late-init
  // `mut v: T; v = p;` family), then overwritten by zero or more plain Use,
  // Arithmetic, or Comparison rvalues whose operands are constants or
  // place-uses of the parameter locals or the user local itself, and a
  // place-copy return of that local. Every carrier is one equal integer width
  // (Bit1 admitted for bool carriers).
  if (function.kind != mir::MirFunctionKind::Function || function.sourceScopes.size() != 1 ||
      function.blocks.size() != 1 || function.locals.size() < 1) {
    return zc::none;
  }

  size_t parameterCount = 0;
  while (parameterCount < function.locals.size() &&
         function.locals[parameterCount].kind == mir::MirLocalKind::Parameter) {
    ++parameterCount;
  }
  const size_t bodyLocalCount = function.locals.size() - parameterCount;
  if (bodyLocalCount < 1) { return zc::none; }
  const auto& localDecl = function.locals[parameterCount];
  if (localDecl.kind != mir::MirLocalKind::UserLocal) { return zc::none; }
  for (size_t i = parameterCount + 1; i < function.locals.size(); ++i) {
    if (function.locals[i].kind != mir::MirLocalKind::Temporary) { return zc::none; }
  }

  auto resultCarrier = integerCarrierFor(function.resultType, semanticTypes);
  if (resultCarrier == zc::none) {
    resultCarrier = boolCarrierFor(function.resultType, semanticTypes);
  }
  if (resultCarrier == zc::none) { return zc::none; }
  const auto resultCarrierValue = ZC_REQUIRE_NONNULL(resultCarrier);
  if (resultCarrierValue.kind() != ValueTypeKind::Integer) { return zc::none; }
  for (const auto& local : function.locals) {
    auto carrier = integerCarrierFor(local.type, semanticTypes);
    if (carrier == zc::none) { carrier = boolCarrierFor(local.type, semanticTypes); }
    if (carrier == zc::none || ZC_REQUIRE_NONNULL(carrier) != resultCarrierValue) {
      return zc::none;
    }
  }

  const auto& block = function.blocks[0];
  if (block.statements.size() < 3) { return zc::none; }

  const auto& liveStatement = block.statements[0];
  const auto& initializeStatement = block.statements[1];
  if (liveStatement.kind() != mir::MirStatementKind::StorageLive ||
      liveStatement.storageLocal() != localDecl.id ||
      initializeStatement.kind() != mir::MirStatementKind::Assign) {
    return zc::none;
  }

  const auto& initializeAssign = initializeStatement.assignmentValue();
  if (initializeAssign.destination.local() != localDecl.id ||
      initializeAssign.destination.projections().size() != 0 ||
      initializeAssign.initialization != mir::MirInitializationKind::Initialize ||
      initializeAssign.value.kind() != mir::MirRvalueKind::Use) {
    return zc::none;
  }
  const auto& initOperand = initializeAssign.value.useValue().operand;
  if (initOperand.kind() == mir::MirOperandKind::Constant) {
    if (initOperand.constantValue().type != localDecl.type) { return zc::none; }
  } else {
    // The late initialization copies a parameter (`mut v: T; v = p;`).
    // Admit a projection-free copy/move place-use of one of the leading
    // parameter locals with the local's type.
    if (initOperand.kind() != mir::MirOperandKind::Copy &&
        initOperand.kind() != mir::MirOperandKind::Move) {
      return zc::none;
    }
    const auto& initPlace = initOperand.place();
    if (initPlace.projections().size() != 0 || initPlace.resultType() != localDecl.type) {
      return zc::none;
    }
    bool initIsParameter = false;
    for (size_t i = 0; i < parameterCount; ++i) {
      if (function.locals[i].id == initPlace.local()) {
        initIsParameter = true;
        break;
      }
    }
    if (!initIsParameter) { return zc::none; }
  }

  auto leafOperand = [&](const mir::MirOperand& operand) -> zc::Maybe<Operand> {
    if (operand.kind() == mir::MirOperandKind::Constant) {
      return lirOperandFor(operand, resultCarrierValue);
    }
    if (operand.place().projections().size() != 0) { return zc::none; }
    const uint32_t ordinal = operand.place().local().ordinal();
    bool declared = false;
    for (const auto& local : function.locals) {
      if (local.id.ordinal() == ordinal) {
        declared = true;
        break;
      }
    }
    if (!declared) { return zc::none; }
    return Operand::localUse(ordinal);
  };

  const uint32_t destinationOrdinal = localDecl.id.ordinal();
  zc::Vector<Statement> statements;
  auto initLowered = leafOperand(initOperand);
  if (initLowered == zc::none) { return zc::none; }
  statements.add(Statement::assign(destinationOrdinal, zc::mv(ZC_REQUIRE_NONNULL(initLowered))));

  // Lower each overwrite write (statements 2 through end-1). Nested binary
  // operands are lowered to temporary locals: StorageLive plus an Initialize
  // Assign of an arithmetic rvalue, then the outer write uses the temporary
  // as a place-use operand.
  for (size_t i = 2; i < block.statements.size(); ++i) {
    const auto& stmt = block.statements[i];
    if (stmt.kind() == mir::MirStatementKind::StorageLive) {
      // LIR locals are always-live slots; StorageLive is a borrow-checker
      // marker with no LIR counterpart. Skip it after validating the local
      // is a declared temporary.
      const auto liveLocal = stmt.storageLocal();
      bool isTemp = false;
      for (size_t t = parameterCount + 1; t < function.locals.size(); ++t) {
        if (function.locals[t].id == liveLocal) {
          isTemp = true;
          break;
        }
      }
      if (!isTemp) { return zc::none; }
      continue;
    }
    if (stmt.kind() != mir::MirStatementKind::Assign) { return zc::none; }
    const auto& assign = stmt.assignmentValue();
    if (assign.destination.projections().size() != 0) { return zc::none; }
    const bool isTempDest = [&]() {
      for (size_t t = parameterCount + 1; t < function.locals.size(); ++t) {
        if (function.locals[t].id == assign.destination.local()) return true;
      }
      return false;
    }();
    if (isTempDest) {
      if (assign.initialization != mir::MirInitializationKind::Initialize) { return zc::none; }
      if (assign.value.kind() == mir::MirRvalueKind::Arithmetic) {
        const auto& arithmetic = assign.value.arithmeticValue();
        auto op = lirArithmeticOpFor(arithmetic, semanticTypes);
        if (op == zc::none) { return zc::none; }
        auto left = leafOperand(arithmetic.left);
        auto right = leafOperand(arithmetic.right);
        if (left == zc::none || right == zc::none) { return zc::none; }
        statements.add(Statement::arithmetic(
            assign.destination.local().ordinal(), ZC_REQUIRE_NONNULL(op),
            zc::mv(ZC_REQUIRE_NONNULL(left)), zc::mv(ZC_REQUIRE_NONNULL(right))));
      } else if (assign.value.kind() == mir::MirRvalueKind::Use) {
        auto lowered = leafOperand(assign.value.useValue().operand);
        if (lowered == zc::none) { return zc::none; }
        statements.add(Statement::assign(assign.destination.local().ordinal(),
                                         zc::mv(ZC_REQUIRE_NONNULL(lowered))));
      } else {
        return zc::none;
      }
      continue;
    }
    if (assign.destination.local() != localDecl.id ||
        assign.initialization != mir::MirInitializationKind::Overwrite) {
      return zc::none;
    }

    if (assign.value.kind() == mir::MirRvalueKind::Use) {
      auto lowered = leafOperand(assign.value.useValue().operand);
      if (lowered == zc::none) { return zc::none; }
      statements.add(Statement::assign(destinationOrdinal, zc::mv(ZC_REQUIRE_NONNULL(lowered))));
    } else if (assign.value.kind() == mir::MirRvalueKind::Arithmetic) {
      const auto& arithmetic = assign.value.arithmeticValue();
      auto op = lirArithmeticOpFor(arithmetic, semanticTypes);
      if (op == zc::none) { return zc::none; }
      if (arithmetic.resultType != localDecl.type) { return zc::none; }
      auto left = leafOperand(arithmetic.left);
      auto right = leafOperand(arithmetic.right);
      if (left == zc::none || right == zc::none) { return zc::none; }
      statements.add(Statement::arithmetic(destinationOrdinal, ZC_REQUIRE_NONNULL(op),
                                           zc::mv(ZC_REQUIRE_NONNULL(left)),
                                           zc::mv(ZC_REQUIRE_NONNULL(right))));
    } else if (assign.value.kind() == mir::MirRvalueKind::Comparison) {
      const auto& comparison = assign.value.comparisonValue();
      auto op = lirComparisonOpFor(comparison, semanticTypes);
      if (comparison.resultType != localDecl.type) { return zc::none; }
      auto left = leafOperand(comparison.left);
      auto right = leafOperand(comparison.right);
      if (left == zc::none || right == zc::none) { return zc::none; }
      statements.add(Statement::compare(destinationOrdinal, op, zc::mv(ZC_REQUIRE_NONNULL(left)),
                                        zc::mv(ZC_REQUIRE_NONNULL(right))));
    } else {
      return zc::none;
    }
  }

  if (block.terminator.kind() != mir::MirTerminatorKind::Return) { return zc::none; }
  const auto& returnValue = block.terminator.returnValue().value;
  if (returnValue == zc::none) { return zc::none; }
  bool returnsLocal = false;
  ZC_IF_SOME(value, returnValue) {
    returnsLocal = value.kind() != mir::MirOperandKind::Constant &&
                   value.place().local() == localDecl.id && value.place().projections().size() == 0;
  }
  if (!returnsLocal) { return zc::none; }

  auto entryId = LirBlockId::fromOrdinal(1);
  if (entryId == zc::none) { return zc::none; }
  zc::Vector<BasicBlock> blocks;
  blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(entryId), zc::mv(statements),
                        Terminator::returnLocal(destinationOrdinal)));

  zc::Vector<Local> parameters;
  for (size_t i = 0; i < parameterCount; ++i) {
    parameters.add(Local(function.locals[i].id.ordinal(), resultCarrierValue));
  }
  zc::Vector<Local> locals;
  locals.add(Local(destinationOrdinal, resultCarrierValue));
  for (size_t t = parameterCount + 1; t < function.locals.size(); ++t) {
    locals.add(Local(function.locals[t].id.ordinal(), resultCarrierValue));
  }

  // A parameter-free overwrite body folds to the reserved no-argument
  // `zom.module_init` entry the runtime `_start` calls; a parameterized body
  // keeps an index-independent reserved symbol and stays object-only.
  zc::String symbol = zc::heapString(parameterCount == 0 ? "zom.module_init" : "zom.overwrite");
  zc::Vector<Function> functions;
  functions.add(Function(function.owner, zc::mv(symbol), resultCarrierValue, zc::mv(parameters),
                         zc::mv(locals), zc::mv(blocks)));
  return Module(zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerSequentialLocalReturn(
    const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes) {
  // Admit the verified sequential-local-return shape where every binding is
  // initialized by a constant literal or a comparison rvalue: one block with
  // N >= 2 user locals, each brought to life by StorageLive plus an
  // initializing Assign of a constant or a comparison over constant/place-use
  // leaves, and a place-copy return of one of the user locals. This is the
  // tuple-destructure, multi-let literal, and comparison-inference slice of
  // the broader sequential-local-return family; aggregate initializers are
  // outside this slice.
  if (function.kind != mir::MirFunctionKind::Function || function.sourceScopes.size() != 1 ||
      function.blocks.size() != 1 || function.locals.size() < 2) {
    return zc::none;
  }
  for (const auto& local : function.locals) {
    if (local.kind != mir::MirLocalKind::UserLocal) { return zc::none; }
  }

  auto resultCarrier = integerCarrierFor(function.resultType, semanticTypes);
  if (resultCarrier == zc::none) { return zc::none; }
  const auto resultCarrierValue = ZC_REQUIRE_NONNULL(resultCarrier);
  if (resultCarrierValue.kind() != ValueTypeKind::Integer) { return zc::none; }

  // Resolve each local's carrier independently. Comparison destinations are
  // bool (Bit1) while their operands may be wider integers, so locals do not
  // all share the result carrier.
  zc::Vector<ValueType> localCarriers;
  for (const auto& local : function.locals) {
    auto carrier = integerCarrierFor(local.type, semanticTypes);
    if (carrier == zc::none) { return zc::none; }
    localCarriers.add(ZC_REQUIRE_NONNULL(carrier));
  }

  const auto& block = function.blocks[0];
  const size_t localCount = function.locals.size();
  if (block.statements.size() != localCount * 2) { return zc::none; }

  // Resolves a comparison leaf operand to its LIR form. Constants use the
  // carrier of their owning local (the comparison's operand type), not the
  // result carrier, because comparison operands may be wider than the bool
  // destination.
  auto leafOperand = [&](const mir::MirOperand& operand,
                         ValueType operandCarrier) -> zc::Maybe<Operand> {
    if (operand.kind() == mir::MirOperandKind::Constant) {
      return lirOperandFor(operand, operandCarrier);
    }
    if (operand.place().projections().size() != 0) { return zc::none; }
    const uint32_t ordinal = operand.place().local().ordinal();
    bool declared = false;
    for (const auto& local : function.locals) {
      if (local.id.ordinal() == ordinal) {
        declared = true;
        break;
      }
    }
    if (!declared) { return zc::none; }
    return Operand::localUse(ordinal);
  };

  // Each pair must be StorageLive(local_i) followed by Assign(local_i = const)
  // or Assign(local_i = comparison).
  for (size_t i = 0; i < localCount; ++i) {
    const auto& liveStatement = block.statements[i * 2];
    const auto& assignStatement = block.statements[i * 2 + 1];
    if (liveStatement.kind() != mir::MirStatementKind::StorageLive ||
        liveStatement.storageLocal() != function.locals[i].id) {
      return zc::none;
    }
    if (assignStatement.kind() != mir::MirStatementKind::Assign) { return zc::none; }
    const auto& assign = assignStatement.assignmentValue();
    if (assign.destination.local() != function.locals[i].id ||
        assign.destination.projections().size() != 0 ||
        assign.initialization != mir::MirInitializationKind::Initialize) {
      return zc::none;
    }
    if (assign.value.kind() == mir::MirRvalueKind::Use) {
      const auto& operand = assign.value.useValue().operand;
      if (operand.kind() != mir::MirOperandKind::Constant ||
          operand.constantValue().type != function.locals[i].type) {
        return zc::none;
      }
    } else if (assign.value.kind() == mir::MirRvalueKind::Comparison) {
      const auto& comparison = assign.value.comparisonValue();
      if (comparison.resultType != function.locals[i].type) { return zc::none; }
      // The destination must be bool (Bit1); the operands share one carrier
      // that may differ from the destination.
      if (localCarriers[i].kind() != ValueTypeKind::Integer ||
          localCarriers[i].integerWidth() != IntegerBitWidth::Bit1) {
        return zc::none;
      }
      // Resolve the operand carrier from the left operand's type.
      ValueType operandCarrier = resultCarrierValue;
      if (comparison.left.kind() == mir::MirOperandKind::Constant) {
        auto carrier = integerCarrierFor(comparison.left.constantValue().type, semanticTypes);
        if (carrier == zc::none) { return zc::none; }
        operandCarrier = ZC_REQUIRE_NONNULL(carrier);
      } else {
        const uint32_t ordinal = comparison.left.place().local().ordinal();
        bool found = false;
        for (size_t j = 0; j < localCount; ++j) {
          if (function.locals[j].id.ordinal() == ordinal) {
            operandCarrier = localCarriers[j];
            found = true;
            break;
          }
        }
        if (!found) { return zc::none; }
      }
      auto left = leafOperand(comparison.left, operandCarrier);
      auto right = leafOperand(comparison.right, operandCarrier);
      if (left == zc::none || right == zc::none) { return zc::none; }
    } else {
      return zc::none;
    }
  }

  if (block.terminator.kind() != mir::MirTerminatorKind::Return) { return zc::none; }
  const auto& returnValue = block.terminator.returnValue().value;
  if (returnValue == zc::none) { return zc::none; }
  uint32_t returnOrdinal = 0;
  ZC_IF_SOME(value, returnValue) {
    if (value.kind() == mir::MirOperandKind::Constant) { return zc::none; }
    if (value.place().projections().size() != 0) { return zc::none; }
    returnOrdinal = value.place().local().ordinal();
    bool declared = false;
    for (const auto& local : function.locals) {
      if (local.id.ordinal() == returnOrdinal) {
        declared = true;
        break;
      }
    }
    if (!declared) { return zc::none; }
  }

  zc::Vector<Statement> statements;
  for (size_t i = 0; i < localCount; ++i) {
    const auto& assign = block.statements[i * 2 + 1].assignmentValue();
    if (assign.value.kind() == mir::MirRvalueKind::Use) {
      const auto& operand = assign.value.useValue().operand;
      auto lowered = lirOperandFor(operand, localCarriers[i]);
      if (lowered == zc::none) { return zc::none; }
      statements.add(
          Statement::assign(function.locals[i].id.ordinal(), zc::mv(ZC_REQUIRE_NONNULL(lowered))));
    } else {
      // Comparison rvalue (validated above).
      const auto& comparison = assign.value.comparisonValue();
      auto op = lirComparisonOpFor(comparison, semanticTypes);
      ValueType operandCarrier = resultCarrierValue;
      if (comparison.left.kind() == mir::MirOperandKind::Constant) {
        auto carrier = integerCarrierFor(comparison.left.constantValue().type, semanticTypes);
        if (carrier == zc::none) { return zc::none; }
        operandCarrier = ZC_REQUIRE_NONNULL(carrier);
      } else {
        const uint32_t ordinal = comparison.left.place().local().ordinal();
        for (size_t j = 0; j < localCount; ++j) {
          if (function.locals[j].id.ordinal() == ordinal) {
            operandCarrier = localCarriers[j];
            break;
          }
        }
      }
      auto left = leafOperand(comparison.left, operandCarrier);
      auto right = leafOperand(comparison.right, operandCarrier);
      if (left == zc::none || right == zc::none) { return zc::none; }
      statements.add(Statement::compare(function.locals[i].id.ordinal(), op,
                                        zc::mv(ZC_REQUIRE_NONNULL(left)),
                                        zc::mv(ZC_REQUIRE_NONNULL(right))));
    }
  }

  auto entryId = LirBlockId::fromOrdinal(1);
  if (entryId == zc::none) { return zc::none; }
  zc::Vector<BasicBlock> blocks;
  blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(entryId), zc::mv(statements),
                        Terminator::returnLocal(returnOrdinal)));

  zc::Vector<Local> locals;
  for (size_t i = 0; i < localCount; ++i) {
    locals.add(Local(function.locals[i].id.ordinal(), localCarriers[i]));
  }

  zc::String symbol = zc::heapString("zom.module_init");
  zc::Vector<Function> functions;
  zc::Vector<Local> parameters;
  functions.add(Function(function.owner, zc::mv(symbol), resultCarrierValue, zc::mv(parameters),
                         zc::mv(locals), zc::mv(blocks)));
  return Module(zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerCallModule(const mir::MirFunction& caller,
                                                    const mir::MirFunction& callee,
                                                    const type::SemanticTypeStore& semanticTypes) {
  // Callee: the scalar constant-return shape (no locals, one block returning a
  // scalar constant). Build its single-block constant-return LIR function.
  if (callee.kind != mir::MirFunctionKind::Function || callee.locals.size() != 0 ||
      callee.blocks.size() != 1) {
    return zc::none;
  }
  auto calleeCarrier = scalarCarrierFor(callee.resultType, semanticTypes);
  if (calleeCarrier == zc::none) { return zc::none; }
  const auto calleeCarrierValue = ZC_REQUIRE_NONNULL(calleeCarrier);
  const auto& calleeBlock = callee.blocks[0];
  if (calleeBlock.statements.size() != 0 ||
      calleeBlock.terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& calleeReturn = calleeBlock.terminator.returnValue().value;
  if (calleeReturn == zc::none) { return zc::none; }
  // One scalar constant: ReturnInteger for an integer carrier, ReturnFloat for a
  // float carrier. The surrounding shape is identical.
  zc::Maybe<IntegerConstant> calleeConstant;
  zc::Maybe<FloatConstant> calleeFloatConstant;
  ZC_IF_SOME(value, calleeReturn) {
    if (value.kind() != mir::MirOperandKind::Constant ||
        value.constantValue().type != callee.resultType) {
      return zc::none;
    }
    const auto floatValue = value.constantValue().value.floatValue();
    if (floatValue != zc::none) {
      if (calleeCarrierValue.kind() != ValueTypeKind::Float) { return zc::none; }
      calleeFloatConstant = floatConstantFrom(ZC_REQUIRE_NONNULL(floatValue), calleeCarrierValue);
      if (calleeFloatConstant == zc::none) { return zc::none; }
    } else {
      const auto integer = value.constantValue().value.integerValue();
      if (integer == zc::none || calleeCarrierValue.kind() != ValueTypeKind::Integer) {
        return zc::none;
      }
      auto bits = zeroExtendedBits(ZC_REQUIRE_NONNULL(integer), calleeCarrierValue.integerWidth());
      if (bits == zc::none) { return zc::none; }
      calleeConstant = IntegerConstant::from(calleeCarrierValue, ZC_REQUIRE_NONNULL(bits));
      if (calleeConstant == zc::none) { return zc::none; }
    }
  }

  // Caller: P leading parameter locals followed by either one result local
  // (initializer shape) or a Temporary + FunctionResult pair (return shape).
  // The call carries no arguments.
  if (caller.kind != mir::MirFunctionKind::Function || caller.locals.size() < 1 ||
      caller.blocks.size() != 2 || caller.resultType != callee.resultType) {
    return zc::none;
  }
  // Split the leading parameter locals from the trailing call/result locals.
  size_t callerParameterCount = 0;
  while (callerParameterCount < caller.locals.size() &&
         caller.locals[callerParameterCount].kind == mir::MirLocalKind::Parameter) {
    ++callerParameterCount;
  }
  const size_t trailingCount = caller.locals.size() - callerParameterCount;
  if (trailingCount != 1 && trailingCount != 2) { return zc::none; }

  auto callerCarrier = scalarCarrierFor(caller.resultType, semanticTypes);
  if (callerCarrier == zc::none) { return zc::none; }
  const auto callerCarrierValue = ZC_REQUIRE_NONNULL(callerCarrier);

  const auto& entry = caller.blocks[0];
  const auto* continuation = mir::findCallContinuation(caller, entry);
  if (continuation == nullptr) { return zc::none; }
  if (entry.terminator.kind() != mir::MirTerminatorKind::Call ||
      continuation->terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& call = entry.terminator.callValue();
  if (call.arguments.size() != 0 || call.destination.projections().size() != 0 ||
      call.normalTarget != continuation->id || call.unwindTarget != zc::none ||
      !call.callee.isSourceFor(callee.owner)) {
    return zc::none;
  }

  const auto& callReturn = continuation->terminator.returnValue().value;
  if (callReturn == zc::none) { return zc::none; }
  bool returnsPlace = false;
  ZC_IF_SOME(value, callReturn) {
    returnsPlace =
        value.kind() != mir::MirOperandKind::Constant && value.place().projections().size() == 0;
  }
  if (!returnsPlace) { return zc::none; }

  // Describes how the trailing locals and the two blocks lower for one shape.
  struct CallerShape {
    uint32_t destinationOrdinal;
    uint32_t resultOrdinal;
    zc::Vector<Local> shapeLocals;
    zc::Vector<Statement> continuationStatements;
  };
  zc::Maybe<CallerShape> shape;

  if (trailingCount == 1) {
    // Initializer shape: one trailing result local R; entry is StorageLive(R) +
    // Call(dest=R); the empty continuation returns R.
    const auto& resultLocal = caller.locals[callerParameterCount];
    const auto& returnOperand = ZC_ASSERT_NONNULL(callReturn);
    if (resultLocal.type != caller.resultType || entry.statements.size() != 1 ||
        entry.statements[0].kind() != mir::MirStatementKind::StorageLive ||
        entry.statements[0].storageLocal() != resultLocal.id ||
        call.destination.local() != resultLocal.id || continuation->statements.size() != 0 ||
        returnOperand.place().local() != resultLocal.id ||
        returnOperand.place().projections().size() != 0) {
      return zc::none;
    }
    zc::Vector<Local> shapeLocals;
    shapeLocals.add(Local(resultLocal.id.ordinal(), callerCarrierValue));
    shape = CallerShape{
        call.destination.local().ordinal(), resultLocal.id.ordinal(), zc::mv(shapeLocals), {}};
  } else {
    // Return shape: a Temporary T (the call destination) and a FunctionResult R;
    // entry is StorageLive(T) + Call(dest=T); the continuation stores R from T
    // (StorageLive(R); Assign(R = move T); StorageDead(T)) and returns R.
    const auto& temporaryLocal = caller.locals[callerParameterCount];
    const auto& resultLocal = caller.locals[callerParameterCount + 1];
    const auto& returnOperand = ZC_ASSERT_NONNULL(callReturn);
    if (temporaryLocal.kind != mir::MirLocalKind::Temporary ||
        resultLocal.kind != mir::MirLocalKind::FunctionResult ||
        temporaryLocal.type != caller.resultType || resultLocal.type != caller.resultType ||
        entry.statements.size() != 1 ||
        entry.statements[0].kind() != mir::MirStatementKind::StorageLive ||
        entry.statements[0].storageLocal() != temporaryLocal.id ||
        call.destination.local() != temporaryLocal.id ||
        returnOperand.place().local() != resultLocal.id ||
        returnOperand.place().projections().size() != 0) {
      return zc::none;
    }
    if (continuation->statements.size() != 3 ||
        continuation->statements[0].kind() != mir::MirStatementKind::StorageLive ||
        continuation->statements[0].storageLocal() != resultLocal.id ||
        continuation->statements[1].kind() != mir::MirStatementKind::Assign ||
        continuation->statements[2].kind() != mir::MirStatementKind::StorageDead ||
        continuation->statements[2].storageLocal() != temporaryLocal.id) {
      return zc::none;
    }
    const auto& moveAssign = continuation->statements[1].assignmentValue();
    if (moveAssign.initialization != mir::MirInitializationKind::Initialize ||
        moveAssign.destination.local() != resultLocal.id ||
        moveAssign.destination.projections().size() != 0 ||
        moveAssign.value.kind() != mir::MirRvalueKind::Use ||
        moveAssign.value.useValue().operand.kind() != mir::MirOperandKind::Move ||
        moveAssign.value.useValue().operand.place().local() != temporaryLocal.id ||
        moveAssign.value.useValue().operand.place().projections().size() != 0) {
      return zc::none;
    }
    zc::Vector<Local> shapeLocals;
    shapeLocals.add(Local(temporaryLocal.id.ordinal(), callerCarrierValue));
    shapeLocals.add(Local(resultLocal.id.ordinal(), callerCarrierValue));
    zc::Vector<Statement> loweredContinuation;
    loweredContinuation.add(Statement::assign(resultLocal.id.ordinal(),
                                              Operand::localUse(temporaryLocal.id.ordinal())));
    shape = CallerShape{call.destination.local().ordinal(), resultLocal.id.ordinal(),
                        zc::mv(shapeLocals), zc::mv(loweredContinuation)};
  }
  if (shape == zc::none) { return zc::none; }
  auto& callerShape = ZC_ASSERT_NONNULL(shape);

  auto callerEntryId = LirBlockId::fromOrdinal(1);
  auto callerContId = LirBlockId::fromOrdinal(2);
  auto calleeEntryId = LirBlockId::fromOrdinal(1);
  if (callerEntryId == zc::none || callerContId == zc::none || calleeEntryId == zc::none) {
    return zc::none;
  }

  zc::Vector<Function> functions;

  // Function 0: the caller. Its call targets function index 1 (the callee),
  // stores the integer result into the destination slot, optionally moves a
  // call temporary into the result slot, and continues to the return.
  {
    zc::Vector<BasicBlock> callerBlocks;
    zc::Vector<Statement> entryStatements;
    zc::Vector<Operand> noArguments;
    auto callTerminator = Terminator::callFunction(
        /*calleeIndex=*/1, callerShape.destinationOrdinal, zc::mv(noArguments),
        ZC_REQUIRE_NONNULL(callerContId));
    if (callTerminator == zc::none) { return zc::none; }
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerEntryId), zc::mv(entryStatements),
                                ZC_REQUIRE_NONNULL(zc::mv(callTerminator))));
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerContId),
                                zc::mv(callerShape.continuationStatements),
                                Terminator::returnLocal(callerShape.resultOrdinal)));
    zc::Vector<Local> parameters;
    for (size_t p = 0; p < callerParameterCount; ++p) {
      auto carrier = scalarCarrierFor(caller.locals[p].type, semanticTypes);
      if (carrier == zc::none) { return zc::none; }
      parameters.add(Local(caller.locals[p].id.ordinal(), ZC_REQUIRE_NONNULL(carrier)));
    }
    functions.add(Function(caller.owner, moduleEntrySymbol(callerParameterCount),
                           callerCarrierValue, zc::mv(parameters), zc::mv(callerShape.shapeLocals),
                           zc::mv(callerBlocks)));
  }

  // Function 1: the callee, a single block returning its scalar constant.
  {
    zc::Vector<BasicBlock> calleeBlocks;
    if (calleeFloatConstant != zc::none) {
      calleeBlocks.add(
          BasicBlock(ZC_REQUIRE_NONNULL(calleeEntryId),
                     Terminator::returnFloat(ZC_REQUIRE_NONNULL(calleeFloatConstant))));
    } else {
      calleeBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(calleeEntryId),
                                  Terminator::returnInteger(ZC_REQUIRE_NONNULL(calleeConstant))));
    }
    functions.add(Function(callee.owner, zc::heapString("zom.callee"), calleeCarrierValue,
                           zc::mv(calleeBlocks)));
  }

  return Module(zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerCallModuleWithArgument(
    const mir::MirFunction& caller, const mir::MirFunction& callee,
    const type::SemanticTypeStore& semanticTypes) {
  return lowerCallModuleWithArgumentIdentity(
      caller, callee, mir::MirCallableIdentity::source(callee.owner), "zom.callee", semanticTypes);
}

namespace {

// Builds the callee LIR function for the single-argument identity shape: one
// Parameter local and one block returning that parameter slot. Returns none
// for every other instance body shape.
zc::Maybe<Function> buildIdentityCalleeFunction(const mir::MirFunction& callee,
                                                zc::StringPtr calleeSymbol,
                                                const ValueType& calleeCarrier) {
  if (callee.kind != mir::MirFunctionKind::Function || callee.locals.size() != 1 ||
      callee.blocks.size() != 1) {
    return zc::none;
  }
  const auto& calleeParam = callee.locals[0];
  if (calleeParam.kind != mir::MirLocalKind::Parameter || calleeParam.type != callee.resultType) {
    return zc::none;
  }
  const uint32_t calleeParamOrdinal = calleeParam.id.ordinal();
  const auto& calleeBlock = callee.blocks[0];
  if (calleeBlock.statements.size() != 0 ||
      calleeBlock.terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& calleeReturn = calleeBlock.terminator.returnValue().value;
  if (calleeReturn == zc::none) { return zc::none; }
  bool calleeReturnsParam = false;
  ZC_IF_SOME(value, calleeReturn) {
    calleeReturnsParam = value.kind() != mir::MirOperandKind::Constant &&
                         value.place().local() == calleeParam.id &&
                         value.place().projections().size() == 0;
  }
  if (!calleeReturnsParam) { return zc::none; }
  zc::Vector<BasicBlock> calleeBlocks;
  zc::Vector<Statement> noStatements;
  auto calleeEntry = LirBlockId::fromOrdinal(1);
  if (calleeEntry == zc::none) { return zc::none; }
  calleeBlocks.add(BasicBlock(ZC_ASSERT_NONNULL(calleeEntry), zc::mv(noStatements),
                              Terminator::returnLocal(calleeParamOrdinal)));
  zc::Vector<Local> parameters;
  parameters.add(Local(calleeParamOrdinal, calleeCarrier));
  zc::Vector<Local> locals;
  return Function(callee.owner, zc::heapString(calleeSymbol), calleeCarrier, zc::mv(parameters),
                  zc::mv(locals), zc::mv(calleeBlocks));
}

// Builds an arithmetic callee LIR function for the monomorphic generic-binary
// shape: P leading parameters (P in 1..kMaxCallArguments), one result local,
// and a single block of `StorageLive(result)` plus
// `Assign(result = <leaf> <op> <leaf>)` returning that result, where each leaf
// is one of the callee's parameters or a scalar constant. This mirrors the
// Source arithmetic-callee slice but emits the function under the instance's
// derived symbol. Returns none for every other instance body shape.
zc::Maybe<Function> buildArithmeticCalleeFunction(const mir::MirFunction& callee,
                                                  zc::StringPtr calleeSymbol,
                                                  const ValueType& calleeCarrier,
                                                  const type::SemanticTypeStore& semanticTypes) {
  if (callee.kind != mir::MirFunctionKind::Function || callee.blocks.size() != 1) {
    return zc::none;
  }
  size_t calleeParameterCount = 0;
  while (calleeParameterCount < callee.locals.size() &&
         callee.locals[calleeParameterCount].kind == mir::MirLocalKind::Parameter) {
    ++calleeParameterCount;
  }
  if (calleeParameterCount < 1 || calleeParameterCount > lir::kMaxCallArguments ||
      callee.locals.size() != calleeParameterCount + 1) {
    return zc::none;
  }
  for (size_t p = 0; p < calleeParameterCount; ++p) {
    if (callee.locals[p].type != callee.resultType) { return zc::none; }
  }
  const auto& calleeResultLocal = callee.locals[calleeParameterCount];
  if (calleeResultLocal.type != callee.resultType) { return zc::none; }
  const auto& calleeBlock = callee.blocks[0];
  if (calleeBlock.statements.size() != 2 ||
      calleeBlock.statements[0].kind() != mir::MirStatementKind::StorageLive ||
      calleeBlock.statements[0].storageLocal() != calleeResultLocal.id ||
      calleeBlock.statements[1].kind() != mir::MirStatementKind::Assign ||
      calleeBlock.terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& computeAssign = calleeBlock.statements[1].assignmentValue();
  if (computeAssign.destination.local() != calleeResultLocal.id ||
      computeAssign.destination.projections().size() != 0 ||
      computeAssign.initialization != mir::MirInitializationKind::Initialize ||
      computeAssign.value.kind() != mir::MirRvalueKind::Arithmetic) {
    return zc::none;
  }
  const auto& arithmetic = computeAssign.value.arithmeticValue();
  auto op = lirArithmeticOpFor(arithmetic, semanticTypes);
  if (op == zc::none || arithmetic.resultType != callee.resultType) { return zc::none; }
  auto calleeLeaf = [&](const mir::MirOperand& operand) -> zc::Maybe<Operand> {
    if (operand.kind() == mir::MirOperandKind::Constant) {
      return lirOperandFor(operand, calleeCarrier);
    }
    if (operand.place().projections().size() != 0) { return zc::none; }
    for (size_t p = 0; p < calleeParameterCount; ++p) {
      if (callee.locals[p].id == operand.place().local()) {
        return Operand::localUse(operand.place().local().ordinal());
      }
    }
    return zc::none;
  };
  auto left = calleeLeaf(arithmetic.left);
  auto right = calleeLeaf(arithmetic.right);
  if (left == zc::none || right == zc::none) { return zc::none; }
  const auto& calleeReturn = calleeBlock.terminator.returnValue().value;
  if (calleeReturn == zc::none) { return zc::none; }
  bool calleeReturnsResult = false;
  ZC_IF_SOME(value, calleeReturn) {
    calleeReturnsResult = value.kind() != mir::MirOperandKind::Constant &&
                          value.place().local() == calleeResultLocal.id &&
                          value.place().projections().size() == 0;
  }
  if (!calleeReturnsResult) { return zc::none; }
  auto calleeEntry = LirBlockId::fromOrdinal(1);
  if (calleeEntry == zc::none) { return zc::none; }
  zc::Vector<Statement> calleeStatements;
  calleeStatements.add(Statement::arithmetic(calleeResultLocal.id.ordinal(), ZC_REQUIRE_NONNULL(op),
                                             zc::mv(ZC_ASSERT_NONNULL(left)),
                                             zc::mv(ZC_ASSERT_NONNULL(right))));
  zc::Vector<BasicBlock> calleeBlocks;
  calleeBlocks.add(BasicBlock(ZC_ASSERT_NONNULL(calleeEntry), zc::mv(calleeStatements),
                              Terminator::returnLocal(calleeResultLocal.id.ordinal())));
  zc::Vector<Local> parameters;
  for (size_t p = 0; p < calleeParameterCount; ++p) {
    parameters.add(Local(callee.locals[p].id.ordinal(), calleeCarrier));
  }
  zc::Vector<Local> locals;
  locals.add(Local(calleeResultLocal.id.ordinal(), calleeCarrier));
  return Function(callee.owner, zc::heapString(calleeSymbol), calleeCarrier, zc::mv(parameters),
                  zc::mv(locals), zc::mv(calleeBlocks));
}

// Builds the caller LIR function for an instance call shape. The caller has two
// blocks (entry Call + continuation Return), passes P arguments (P in
// 1..kMaxCallArguments), each an integer constant or a leading-parameter use,
// and is either the trailing-one-local initializer shape or the
// trailing-two-local Temporary/FunctionResult return shape. Its call targets
// `calleeIndex` and it is emitted under `callerSymbol`. The call edge must
// name `expectedCallee` and carry exactly one argument per callee parameter,
// all sharing the callee's scalar result carrier. Returns none for every other
// caller shape.
zc::Maybe<Function> buildMonoCallerFunction(const mir::MirFunction& caller,
                                            const mir::MirFunction& callee,
                                            const mir::MirCallableIdentity& expectedCallee,
                                            const ValueType& calleeCarrier,
                                            const type::SemanticTypeStore& semanticTypes,
                                            uint32_t calleeIndex, zc::StringPtr callerSymbol) {
  if (caller.kind != mir::MirFunctionKind::Function || caller.locals.size() < 1 ||
      caller.blocks.size() != 2 || caller.resultType != callee.resultType) {
    return zc::none;
  }
  size_t callerParameterCount = 0;
  while (callerParameterCount < caller.locals.size() &&
         caller.locals[callerParameterCount].kind == mir::MirLocalKind::Parameter) {
    ++callerParameterCount;
  }
  const size_t trailingCount = caller.locals.size() - callerParameterCount;

  // The callee's leading parameter locals are its call-argument slots.
  size_t calleeParameterCount = 0;
  while (calleeParameterCount < callee.locals.size() &&
         callee.locals[calleeParameterCount].kind == mir::MirLocalKind::Parameter) {
    ++calleeParameterCount;
  }
  if (calleeParameterCount < 1 || calleeParameterCount > lir::kMaxCallArguments) {
    return zc::none;
  }
  // Every callee parameter rides its own scalar carrier; the call result rides
  // the callee result carrier. Parameter widths need not match each other or
  // the result width.
  zc::Vector<ValueType> argumentCarriers;
  for (size_t p = 0; p < calleeParameterCount; ++p) {
    auto parameterCarrier = scalarCarrierFor(callee.locals[p].type, semanticTypes);
    if (parameterCarrier == zc::none) { return zc::none; }
    argumentCarriers.add(ZC_REQUIRE_NONNULL(parameterCarrier));
  }

  const auto& entry = caller.blocks[0];
  const auto* continuation = mir::findCallContinuation(caller, entry);
  if (continuation == nullptr) { return zc::none; }
  if (entry.terminator.kind() != mir::MirTerminatorKind::Call ||
      continuation->terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& call = entry.terminator.callValue();
  if (call.arguments.size() != calleeParameterCount || call.destination.projections().size() != 0 ||
      call.normalTarget != continuation->id || call.unwindTarget != zc::none ||
      call.callee != expectedCallee) {
    return zc::none;
  }

  auto namesLeadingParameter = [&](const mir::MirOperand& operand) -> bool {
    if (operand.kind() == mir::MirOperandKind::Constant ||
        operand.place().projections().size() != 0) {
      return false;
    }
    const uint32_t ordinal = operand.place().local().ordinal();
    for (size_t p = 0; p < callerParameterCount; ++p) {
      if (caller.locals[p].id.ordinal() == ordinal) { return true; }
    }
    return false;
  };
  zc::Vector<Operand> argumentOperands;
  for (size_t argumentIndex = 0; argumentIndex < call.arguments.size(); ++argumentIndex) {
    const auto& argument = call.arguments[argumentIndex];
    zc::Maybe<Operand> argumentOperand;
    if (argument.kind() == mir::MirOperandKind::Constant) {
      if (argument.constantValue().type != callee.locals[argumentIndex].type) { return zc::none; }
      argumentOperand = lirOperandFor(argument, argumentCarriers[argumentIndex]);
    } else if (namesLeadingParameter(argument)) {
      argumentOperand = lirOperandFor(argument, argumentCarriers[argumentIndex]);
    }
    if (argumentOperand == zc::none) { return zc::none; }
    argumentOperands.add(zc::mv(ZC_ASSERT_NONNULL(argumentOperand)));
  }

  struct CallerShape {
    uint32_t destinationOrdinal;
    uint32_t resultOrdinal;
    zc::Vector<Local> shapeLocals;
    zc::Vector<Statement> continuationStatements;
  };
  zc::Maybe<CallerShape> shape;

  const auto& callReturn = continuation->terminator.returnValue().value;
  if (callReturn == zc::none) { return zc::none; }
  bool returnsPlace = false;
  ZC_IF_SOME(value, callReturn) {
    returnsPlace =
        value.kind() != mir::MirOperandKind::Constant && value.place().projections().size() == 0;
  }
  if (!returnsPlace) { return zc::none; }

  if (trailingCount == 1) {
    const auto& resultLocal = caller.locals[callerParameterCount];
    const auto& returnOperand = ZC_ASSERT_NONNULL(callReturn);
    if (resultLocal.kind != mir::MirLocalKind::UserLocal || resultLocal.type != caller.resultType ||
        entry.statements.size() != 1 ||
        entry.statements[0].kind() != mir::MirStatementKind::StorageLive ||
        entry.statements[0].storageLocal() != resultLocal.id ||
        call.destination.local() != resultLocal.id || continuation->statements.size() != 0 ||
        returnOperand.place().local() != resultLocal.id ||
        returnOperand.place().projections().size() != 0) {
      return zc::none;
    }
    zc::Vector<Local> shapeLocals;
    shapeLocals.add(Local(resultLocal.id.ordinal(), calleeCarrier));
    shape = CallerShape{
        call.destination.local().ordinal(), resultLocal.id.ordinal(), zc::mv(shapeLocals), {}};
  } else if (trailingCount == 2) {
    const auto& temporaryLocal = caller.locals[callerParameterCount];
    const auto& resultLocal = caller.locals[callerParameterCount + 1];
    const auto& returnOperand = ZC_ASSERT_NONNULL(callReturn);
    if (temporaryLocal.kind != mir::MirLocalKind::Temporary ||
        resultLocal.kind != mir::MirLocalKind::FunctionResult ||
        temporaryLocal.type != caller.resultType || resultLocal.type != caller.resultType ||
        entry.statements.size() != 1 ||
        entry.statements[0].kind() != mir::MirStatementKind::StorageLive ||
        entry.statements[0].storageLocal() != temporaryLocal.id ||
        call.destination.local() != temporaryLocal.id ||
        returnOperand.place().local() != resultLocal.id ||
        returnOperand.place().projections().size() != 0) {
      return zc::none;
    }
    if (continuation->statements.size() != 3 ||
        continuation->statements[0].kind() != mir::MirStatementKind::StorageLive ||
        continuation->statements[0].storageLocal() != resultLocal.id ||
        continuation->statements[1].kind() != mir::MirStatementKind::Assign ||
        continuation->statements[2].kind() != mir::MirStatementKind::StorageDead ||
        continuation->statements[2].storageLocal() != temporaryLocal.id) {
      return zc::none;
    }
    const auto& moveAssign = continuation->statements[1].assignmentValue();
    if (moveAssign.initialization != mir::MirInitializationKind::Initialize ||
        moveAssign.destination.local() != resultLocal.id ||
        moveAssign.destination.projections().size() != 0 ||
        moveAssign.value.kind() != mir::MirRvalueKind::Use ||
        moveAssign.value.useValue().operand.kind() != mir::MirOperandKind::Move ||
        moveAssign.value.useValue().operand.place().local() != temporaryLocal.id ||
        moveAssign.value.useValue().operand.place().projections().size() != 0) {
      return zc::none;
    }
    zc::Vector<Local> shapeLocals;
    shapeLocals.add(Local(temporaryLocal.id.ordinal(), calleeCarrier));
    shapeLocals.add(Local(resultLocal.id.ordinal(), calleeCarrier));
    zc::Vector<Statement> loweredContinuation;
    loweredContinuation.add(Statement::assign(resultLocal.id.ordinal(),
                                              Operand::localUse(temporaryLocal.id.ordinal())));
    shape = CallerShape{call.destination.local().ordinal(), resultLocal.id.ordinal(),
                        zc::mv(shapeLocals), zc::mv(loweredContinuation)};
  } else {
    return zc::none;
  }
  if (shape == zc::none) { return zc::none; }
  auto& callerShape = ZC_ASSERT_NONNULL(shape);

  auto callerEntryId = LirBlockId::fromOrdinal(1);
  auto callerContId = LirBlockId::fromOrdinal(2);
  if (callerEntryId == zc::none || callerContId == zc::none) { return zc::none; }

  zc::Vector<BasicBlock> callerBlocks;
  zc::Vector<Statement> entryStatements;
  auto callTerminator =
      Terminator::callFunction(calleeIndex, callerShape.destinationOrdinal,
                               zc::mv(argumentOperands), ZC_REQUIRE_NONNULL(callerContId));
  if (callTerminator == zc::none) { return zc::none; }
  callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerEntryId), zc::mv(entryStatements),
                              ZC_REQUIRE_NONNULL(zc::mv(callTerminator))));
  callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerContId),
                              zc::mv(callerShape.continuationStatements),
                              Terminator::returnLocal(callerShape.resultOrdinal)));
  zc::Vector<Local> parameters;
  for (size_t p = 0; p < callerParameterCount; ++p) {
    auto carrier = scalarCarrierFor(caller.locals[p].type, semanticTypes);
    if (carrier == zc::none) { return zc::none; }
    parameters.add(Local(caller.locals[p].id.ordinal(), ZC_REQUIRE_NONNULL(carrier)));
  }
  return Function(caller.owner, zc::heapString(callerSymbol), calleeCarrier, zc::mv(parameters),
                  zc::mv(callerShape.shapeLocals), zc::mv(callerBlocks));
}

}  // namespace

zc::Maybe<Module> MirToLirLowering::lowerCallModuleWithArgumentIdentity(
    const mir::MirFunction& caller, const mir::MirFunction& callee,
    const mir::MirCallableIdentity& expectedCallee, zc::StringPtr calleeSymbol,
    const type::SemanticTypeStore& semanticTypes) {
  // Callee: the single-parameter return shape (one Parameter local, one block
  // returning a place-use of that parameter).
  auto calleeCarrier = scalarCarrierFor(callee.resultType, semanticTypes);
  if (calleeCarrier == zc::none) { return zc::none; }
  const auto calleeCarrierValue = ZC_REQUIRE_NONNULL(calleeCarrier);
  auto calleeFunction = buildIdentityCalleeFunction(callee, calleeSymbol, calleeCarrierValue);
  if (calleeFunction == zc::none) { return zc::none; }

  // The caller is either of two verified shapes over P leading parameter
  // locals (trailing-one-local initializer or trailing-two-local
  // Temporary/FunctionResult return), each sharing one extracted builder with
  // the multi-unit monomorphic path. The two-function module places the callee
  // at positional index 1 and folds the caller to its entry symbol.
  size_t callerParameterCount = 0;
  while (callerParameterCount < caller.locals.size() &&
         caller.locals[callerParameterCount].kind == mir::MirLocalKind::Parameter) {
    ++callerParameterCount;
  }
  auto callerFunction =
      buildMonoCallerFunction(caller, callee, expectedCallee, calleeCarrierValue, semanticTypes,
                              /*calleeIndex=*/1, moduleEntrySymbol(callerParameterCount));
  if (callerFunction == zc::none) { return zc::none; }

  zc::Vector<Function> functions;
  functions.add(zc::mv(ZC_ASSERT_NONNULL(callerFunction)));
  functions.add(zc::mv(ZC_ASSERT_NONNULL(calleeFunction)));
  return Module(zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerMonomorphicCallModule(
    zc::ArrayPtr<const MonoCallUnit> units, const type::SemanticTypeStore& semanticTypes) {
  if (units.size() == 0) { return zc::none; }

  // One plan per distinct instance, in first-reference order. Two units naming
  // the same InstanceId share one emitted callee function; the positional index
  // of each plan is assigned after the caller block (callers are emitted first).
  struct InstancePlan {
    const mir::MirFunction* body;
    ir::InstanceId instance;
    zc::String symbol;
  };
  zc::Vector<InstancePlan> instancePlans;
  for (const auto& unit : units) {
    if (unit.caller == nullptr || unit.callee == nullptr ||
        unit.calleeIdentity.kind() != mir::MirCallableIdentityKind::Instance) {
      return zc::none;
    }
    const auto instanceId = unit.calleeIdentity.instanceValue();
    bool alreadyPlanned = false;
    for (const auto& plan : instancePlans) {
      if (plan.instance == instanceId) {
        if (plan.body != unit.callee) { return zc::none; }
        alreadyPlanned = true;
        break;
      }
    }
    if (alreadyPlanned) { continue; }
    auto symbol = ir::deriveMonoInstanceSymbol(unit.calleeFrame);
    if (symbol == zc::none) { return zc::none; }
    instancePlans.add(InstancePlan{unit.callee, instanceId, zc::mv(ZC_ASSERT_NONNULL(symbol))});
  }

  // Callers occupy positional indices [0, units.size()). The first parameter-
  // free caller folds to zom.module_init so the module runs natively; every
  // other root gets a unique zom.standalone_<N> symbol (the first parameterized
  // caller alone keeps zom.caller, matching the two-function call slice).
  zc::Vector<Function> functions;
  bool moduleInitAssigned = false;
  bool callerSymbolAssigned = false;
  for (size_t unitIndex = 0; unitIndex < units.size(); ++unitIndex) {
    const auto& unit = units[unitIndex];
    size_t callerParameterCount = 0;
    while (callerParameterCount < unit.caller->locals.size() &&
           unit.caller->locals[callerParameterCount].kind == mir::MirLocalKind::Parameter) {
      ++callerParameterCount;
    }
    zc::String callerSymbol;
    if (callerParameterCount == 0) {
      if (!moduleInitAssigned) {
        callerSymbol = zc::heapString("zom.module_init");
        moduleInitAssigned = true;
      } else {
        callerSymbol = zc::str("zom.standalone_", unitIndex);
      }
    } else {
      if (!callerSymbolAssigned) {
        callerSymbol = zc::heapString("zom.caller");
        callerSymbolAssigned = true;
      } else {
        callerSymbol = zc::str("zom.standalone_", unitIndex);
      }
    }

    size_t planIndex = 0;
    while (planIndex < instancePlans.size() &&
           instancePlans[planIndex].instance != unit.calleeIdentity.instanceValue()) {
      ++planIndex;
    }
    if (planIndex == instancePlans.size()) { return zc::none; }
    const uint32_t calleeIndex = static_cast<uint32_t>(units.size() + planIndex);

    auto calleeCarrier = scalarCarrierFor(unit.callee->resultType, semanticTypes);
    if (calleeCarrier == zc::none) { return zc::none; }
    auto callerFunction = buildMonoCallerFunction(*unit.caller, *unit.callee, unit.calleeIdentity,
                                                  ZC_REQUIRE_NONNULL(calleeCarrier), semanticTypes,
                                                  calleeIndex, callerSymbol);
    if (callerFunction == zc::none) { return zc::none; }
    functions.add(zc::mv(ZC_ASSERT_NONNULL(callerFunction)));
  }

  // Distinct instance bodies are appended once, in first-reference order, each
  // under its derived zom.mono symbol. A body lowers either as the single-
  // parameter return shape or as the one-block arithmetic-callee shape
  // (`StorageLive(r); r = <leaf> <op> <leaf>; return r`).
  for (const auto& plan : instancePlans) {
    auto calleeCarrier = scalarCarrierFor(plan.body->resultType, semanticTypes);
    if (calleeCarrier == zc::none) { return zc::none; }
    const auto carrier = ZC_REQUIRE_NONNULL(calleeCarrier);
    auto calleeFunction = buildIdentityCalleeFunction(*plan.body, plan.symbol, carrier);
    if (calleeFunction == zc::none) {
      calleeFunction =
          buildArithmeticCalleeFunction(*plan.body, plan.symbol, carrier, semanticTypes);
    }
    if (calleeFunction == zc::none) { return zc::none; }
    functions.add(zc::mv(ZC_ASSERT_NONNULL(calleeFunction)));
  }

  return Module(zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerCallModuleWithLeadingLocalCallee(
    const mir::MirFunction& caller, const mir::MirFunction& callee,
    const type::SemanticTypeStore& semanticTypes) {
  // Callee: the four-block leading-local conditional return shape, lowered by
  // the dedicated single-function slice and re-emitted under the callee
  // symbol. Caller: the two-block call+return shape with a single constant
  // argument, exactly as `lowerCallModuleWithConditionalCallee` admits.
  auto loweredCallee = lowerLeadingLocalConditionalReturn(callee, semanticTypes);
  if (loweredCallee == zc::none) { return zc::none; }
  auto calleeFunctions = ZC_ASSERT_NONNULL(loweredCallee).takeFunctions();
  if (calleeFunctions.size() != 1) { return zc::none; }

  if (caller.kind != mir::MirFunctionKind::Function || caller.locals.size() < 1 ||
      caller.blocks.size() != 2 || caller.resultType != callee.resultType) {
    return zc::none;
  }
  size_t callerParameterCount = 0;
  while (callerParameterCount < caller.locals.size() &&
         caller.locals[callerParameterCount].kind == mir::MirLocalKind::Parameter) {
    ++callerParameterCount;
  }
  const size_t callerTrailingCount = caller.locals.size() - callerParameterCount;
  if (callerTrailingCount != 1 && callerTrailingCount != 2) { return zc::none; }

  const auto& callerEntry = caller.blocks[0];
  const auto* callerContinuation = mir::findCallContinuation(caller, callerEntry);
  if (callerContinuation == nullptr) { return zc::none; }
  if (callerEntry.terminator.kind() != mir::MirTerminatorKind::Call ||
      callerContinuation->terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& call = callerEntry.terminator.callValue();
  if (call.arguments.size() != 1 || call.destination.projections().size() != 0 ||
      call.normalTarget != callerContinuation->id || call.unwindTarget != zc::none ||
      !call.callee.isSourceFor(callee.owner)) {
    return zc::none;
  }
  auto calleeResultCarrier = integerCarrierFor(callee.resultType, semanticTypes);
  if (calleeResultCarrier == zc::none) { return zc::none; }
  const auto calleeResultCarrierValue = ZC_REQUIRE_NONNULL(calleeResultCarrier);
  const auto& callReturn = callerContinuation->terminator.returnValue().value;
  if (callReturn == zc::none) { return zc::none; }
  struct CallerShape {
    uint32_t destinationOrdinal;
    uint32_t resultOrdinal;
    zc::Vector<Local> shapeLocals;
    zc::Vector<Statement> continuationStatements;
  };
  zc::Maybe<CallerShape> callerShape;
  if (callerTrailingCount == 1) {
    const auto& resultLocal = caller.locals[callerParameterCount];
    const auto& returnOperand = ZC_ASSERT_NONNULL(callReturn);
    if ((resultLocal.kind != mir::MirLocalKind::UserLocal &&
         resultLocal.kind != mir::MirLocalKind::FunctionResult) ||
        resultLocal.type != caller.resultType || callerEntry.statements.size() != 1 ||
        callerEntry.statements[0].kind() != mir::MirStatementKind::StorageLive ||
        callerEntry.statements[0].storageLocal() != resultLocal.id ||
        call.destination.local() != resultLocal.id || callerContinuation->statements.size() != 0 ||
        returnOperand.place().local() != resultLocal.id ||
        returnOperand.place().projections().size() != 0) {
      return zc::none;
    }
    zc::Vector<Local> shapeLocals;
    shapeLocals.add(Local(resultLocal.id.ordinal(), calleeResultCarrierValue));
    callerShape = CallerShape{
        call.destination.local().ordinal(), resultLocal.id.ordinal(), zc::mv(shapeLocals), {}};
  } else {
    const auto& temporaryLocal = caller.locals[callerParameterCount];
    const auto& resultLocal = caller.locals[callerParameterCount + 1];
    const auto& returnOperand = ZC_ASSERT_NONNULL(callReturn);
    if (temporaryLocal.kind != mir::MirLocalKind::Temporary ||
        resultLocal.kind != mir::MirLocalKind::FunctionResult ||
        temporaryLocal.type != caller.resultType || resultLocal.type != caller.resultType ||
        callerEntry.statements.size() != 1 ||
        callerEntry.statements[0].kind() != mir::MirStatementKind::StorageLive ||
        callerEntry.statements[0].storageLocal() != temporaryLocal.id ||
        call.destination.local() != temporaryLocal.id ||
        returnOperand.place().local() != resultLocal.id ||
        returnOperand.place().projections().size() != 0) {
      return zc::none;
    }
    if (callerContinuation->statements.size() != 3 ||
        callerContinuation->statements[0].kind() != mir::MirStatementKind::StorageLive ||
        callerContinuation->statements[0].storageLocal() != resultLocal.id ||
        callerContinuation->statements[1].kind() != mir::MirStatementKind::Assign ||
        callerContinuation->statements[2].kind() != mir::MirStatementKind::StorageDead ||
        callerContinuation->statements[2].storageLocal() != temporaryLocal.id) {
      return zc::none;
    }
    const auto& moveAssign = callerContinuation->statements[1].assignmentValue();
    if (moveAssign.initialization != mir::MirInitializationKind::Initialize ||
        moveAssign.destination.local() != resultLocal.id ||
        moveAssign.destination.projections().size() != 0 ||
        moveAssign.value.kind() != mir::MirRvalueKind::Use ||
        moveAssign.value.useValue().operand.kind() != mir::MirOperandKind::Move ||
        moveAssign.value.useValue().operand.place().local() != temporaryLocal.id ||
        moveAssign.value.useValue().operand.place().projections().size() != 0) {
      return zc::none;
    }
    zc::Vector<Local> shapeLocals;
    shapeLocals.add(Local(temporaryLocal.id.ordinal(), calleeResultCarrierValue));
    shapeLocals.add(Local(resultLocal.id.ordinal(), calleeResultCarrierValue));
    zc::Vector<Statement> continuation;
    continuation.add(Statement::assign(resultLocal.id.ordinal(),
                                       Operand::localUse(temporaryLocal.id.ordinal())));
    callerShape = CallerShape{call.destination.local().ordinal(), resultLocal.id.ordinal(),
                              zc::mv(shapeLocals), zc::mv(continuation)};
  }
  if (callerShape == zc::none) { return zc::none; }
  auto& cs = ZC_ASSERT_NONNULL(callerShape);

  const auto& argument = call.arguments[0];
  if (argument.kind() != mir::MirOperandKind::Constant) { return zc::none; }
  auto argumentCarrier = boolCarrierFor(argument.constantValue().type, semanticTypes);
  if (argumentCarrier == zc::none) {
    argumentCarrier = integerCarrierFor(argument.constantValue().type, semanticTypes);
  }
  if (argumentCarrier == zc::none) {
    argumentCarrier = enumCarrierFor(argument.constantValue().type, semanticTypes);
  }
  if (argumentCarrier == zc::none) { return zc::none; }
  auto loweredArgument = lirOperandFor(argument, ZC_REQUIRE_NONNULL(argumentCarrier));
  if (loweredArgument == zc::none) { return zc::none; }

  auto callerEntryId = LirBlockId::fromOrdinal(1);
  auto callerContId = LirBlockId::fromOrdinal(2);
  if (callerEntryId == zc::none || callerContId == zc::none) { return zc::none; }

  zc::Vector<Function> functions;
  {
    zc::Vector<BasicBlock> callerBlocks;
    zc::Vector<Statement> entryStatements;
    zc::Vector<Operand> argumentOperands;
    argumentOperands.add(zc::mv(ZC_REQUIRE_NONNULL(loweredArgument)));
    auto callTerminator =
        Terminator::callFunction(/*calleeIndex=*/1, cs.destinationOrdinal, zc::mv(argumentOperands),
                                 ZC_REQUIRE_NONNULL(callerContId));
    if (callTerminator == zc::none) { return zc::none; }
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerEntryId), zc::mv(entryStatements),
                                ZC_REQUIRE_NONNULL(zc::mv(callTerminator))));
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerContId), zc::mv(cs.continuationStatements),
                                Terminator::returnLocal(cs.resultOrdinal)));
    zc::Vector<Local> parameters;
    for (size_t p = 0; p < callerParameterCount; ++p) {
      auto carrier = integerCarrierFor(caller.locals[p].type, semanticTypes);
      if (carrier == zc::none) { return zc::none; }
      parameters.add(Local(caller.locals[p].id.ordinal(), ZC_REQUIRE_NONNULL(carrier)));
    }
    functions.add(Function(caller.owner, moduleEntrySymbol(callerParameterCount),
                           calleeResultCarrierValue, zc::mv(parameters), zc::mv(cs.shapeLocals),
                           zc::mv(callerBlocks)));
  }
  functions.add(zc::mv(calleeFunctions[0]).withSymbol(zc::heapString("zom.callee")));
  return Module(zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerCallModuleWithConditionalCallee(
    const mir::MirFunction& caller, const mir::MirFunction& callee,
    const type::SemanticTypeStore& semanticTypes) {
  // Callee: the four-block conditional return shape, either the boolean-
  // conditional stride (2 locals: one parameter, one result; entry is
  // StorageLive(result) + SwitchInt on the parameter), the equality-
  // conditional stride (3 locals: one parameter, one result, one bool
  // temporary; entry is StorageLive(result) + StorageLive(temp) +
  // Assign(temp = Comparison or bare bool copy) + SwitchInt on the temp),
  // or the conjunctive stride (5 locals: two parameters, one result, two
  // bool temporaries; entry is StorageLive(result) + StorageLive(guardTemp) +
  // Assign(guardTemp = Comparison) + StorageLive(conjTemp) +
  // Assign(conjTemp = BitAnd) + SwitchInt on the conjTemp).
  if (callee.kind != mir::MirFunctionKind::Function || callee.sourceScopes.size() != 1 ||
      (callee.locals.size() != 2 && callee.locals.size() != 3 && callee.locals.size() != 5) ||
      callee.blocks.size() != 4) {
    return zc::none;
  }
  const bool isEqualityStride = callee.locals.size() == 3;
  const bool isConjunctiveStride = callee.locals.size() == 5;
  // Bare-condition stride: the equality stride's temp is assigned a Use (copy
  // of a bool parameter) instead of a Comparison rvalue.
  bool isBareCondition = false;
  const size_t calleeParameterCount =
      isConjunctiveStride ? 2 : (isEqualityStride ? 1 : callee.locals.size() - 1);
  const auto& calleeResult = callee.locals[calleeParameterCount];
  if (calleeResult.kind != mir::MirLocalKind::FunctionResult ||
      calleeResult.type != callee.resultType) {
    return zc::none;
  }
  for (size_t i = 0; i < calleeParameterCount; ++i) {
    if (callee.locals[i].kind != mir::MirLocalKind::Parameter) { return zc::none; }
  }
  const mir::MirLocalDeclaration* calleeTemp = nullptr;
  const mir::MirLocalDeclaration* calleeConjTemp = nullptr;
  if (isEqualityStride) {
    calleeTemp = &callee.locals[2];
    if (calleeTemp->kind != mir::MirLocalKind::Temporary) { return zc::none; }
  }
  if (isConjunctiveStride) {
    calleeTemp = &callee.locals[3];
    calleeConjTemp = &callee.locals[4];
    if (calleeTemp->kind != mir::MirLocalKind::Temporary ||
        calleeConjTemp->kind != mir::MirLocalKind::Temporary) {
      return zc::none;
    }
  }
  auto calleeResultCarrier = integerCarrierFor(callee.resultType, semanticTypes);
  if (calleeResultCarrier == zc::none) { return zc::none; }
  const auto calleeResultCarrierValue = ZC_REQUIRE_NONNULL(calleeResultCarrier);
  const uint32_t calleeResultOrdinal = calleeResult.id.ordinal();

  const auto& calleeEntry = callee.blocks[0];
  const mir::MirBasicBlock* calleeThen = nullptr;
  const mir::MirBasicBlock* calleeElse = nullptr;
  const mir::MirBasicBlock* calleeJoin = nullptr;
  if (!mir::resolveDiamondCfg(callee, calleeThen, calleeElse, calleeJoin)) { return zc::none; }

  if (isConjunctiveStride) {
    // Conjunctive stride: StorageLive(result), StorageLive(guardTemp),
    // Assign(guardTemp = Comparison), StorageLive(conjTemp),
    // Assign(conjTemp = BitAnd).
    if (calleeEntry.statements.size() != 5 ||
        calleeEntry.statements[0].kind() != mir::MirStatementKind::StorageLive ||
        calleeEntry.statements[0].storageLocal() != calleeResult.id ||
        calleeEntry.statements[1].kind() != mir::MirStatementKind::StorageLive ||
        calleeEntry.statements[1].storageLocal() != calleeTemp->id ||
        calleeEntry.statements[2].kind() != mir::MirStatementKind::Assign ||
        calleeEntry.statements[3].kind() != mir::MirStatementKind::StorageLive ||
        calleeEntry.statements[3].storageLocal() != calleeConjTemp->id ||
        calleeEntry.statements[4].kind() != mir::MirStatementKind::Assign ||
        calleeEntry.terminator.kind() != mir::MirTerminatorKind::SwitchInt) {
      return zc::none;
    }
    const auto& guardAssign = calleeEntry.statements[2].assignmentValue();
    if (guardAssign.destination.local() != calleeTemp->id ||
        guardAssign.destination.projections().size() != 0 ||
        guardAssign.value.kind() != mir::MirRvalueKind::Comparison) {
      return zc::none;
    }
    const auto& conjAssign = calleeEntry.statements[4].assignmentValue();
    if (conjAssign.destination.local() != calleeConjTemp->id ||
        conjAssign.destination.projections().size() != 0 ||
        conjAssign.value.kind() != mir::MirRvalueKind::Arithmetic) {
      return zc::none;
    }
  } else if (isEqualityStride) {
    // Equality stride: StorageLive(result), StorageLive(temp), Assign(temp = Comparison
    // or bare bool copy).
    if (calleeEntry.statements.size() != 3 ||
        calleeEntry.statements[0].kind() != mir::MirStatementKind::StorageLive ||
        calleeEntry.statements[0].storageLocal() != calleeResult.id ||
        calleeEntry.statements[1].kind() != mir::MirStatementKind::StorageLive ||
        calleeEntry.statements[1].storageLocal() != calleeTemp->id ||
        calleeEntry.statements[2].kind() != mir::MirStatementKind::Assign ||
        calleeEntry.terminator.kind() != mir::MirTerminatorKind::SwitchInt) {
      return zc::none;
    }
    const auto& tempAssign = calleeEntry.statements[2].assignmentValue();
    if (tempAssign.destination.local() != calleeTemp->id ||
        tempAssign.destination.projections().size() != 0 ||
        (tempAssign.value.kind() != mir::MirRvalueKind::Comparison &&
         tempAssign.value.kind() != mir::MirRvalueKind::Use)) {
      return zc::none;
    }
    isBareCondition = tempAssign.value.kind() == mir::MirRvalueKind::Use;
  } else {
    // Boolean stride: StorageLive(result) only.
    if (calleeEntry.statements.size() != 1 ||
        calleeEntry.statements[0].kind() != mir::MirStatementKind::StorageLive ||
        calleeEntry.statements[0].storageLocal() != calleeResult.id ||
        calleeEntry.terminator.kind() != mir::MirTerminatorKind::SwitchInt) {
      return zc::none;
    }
  }
  const auto& calleeSwitch = calleeEntry.terminator.switchIntValue();
  if (calleeSwitch.discriminant.kind() != mir::MirOperandKind::Copy ||
      calleeSwitch.discriminant.place().projections().size() != 0 ||
      calleeSwitch.arms.size() != 2) {
    return zc::none;
  }
  if (isConjunctiveStride) {
    // The discriminant must be the conjunction temp.
    if (calleeSwitch.discriminant.place().local() != calleeConjTemp->id) { return zc::none; }
  } else if (isEqualityStride) {
    // The discriminant must be the comparison temp.
    if (calleeSwitch.discriminant.place().local() != calleeTemp->id) { return zc::none; }
  } else {
    // The discriminant must be the bool parameter.
    bool calleeConditionIsParameter = false;
    for (size_t i = 0; i < calleeParameterCount; ++i) {
      if (callee.locals[i].id == calleeSwitch.discriminant.place().local()) {
        calleeConditionIsParameter = true;
        if (boolCarrierFor(callee.locals[i].type, semanticTypes) == zc::none) { return zc::none; }
      }
    }
    if (!calleeConditionIsParameter) { return zc::none; }
  }
  const uint32_t calleeConditionOrdinal = calleeSwitch.discriminant.place().local().ordinal();
  const auto calleeTrueTarget = calleeSwitch.arms[0].target.ordinal();
  const auto calleeFalseTarget = calleeSwitch.arms[1].target.ordinal();
  if (calleeTrueTarget != calleeThen->id.ordinal() ||
      calleeFalseTarget != calleeElse->id.ordinal() ||
      calleeSwitch.defaultTarget != calleeElse->id) {
    return zc::none;
  }

  auto lowerCalleeArm = [&](const mir::MirBasicBlock& branch, zc::Vector<Statement>& out) -> bool {
    if (branch.statements.size() != 1 ||
        branch.statements[0].kind() != mir::MirStatementKind::Assign ||
        branch.terminator.kind() != mir::MirTerminatorKind::Goto ||
        branch.terminator.gotoValue().target != calleeJoin->id) {
      return false;
    }
    const auto& assignment = branch.statements[0].assignmentValue();
    if (assignment.destination.local() != calleeResult.id ||
        assignment.destination.projections().size() != 0 ||
        assignment.value.kind() != mir::MirRvalueKind::Use) {
      return false;
    }
    const auto& operand = assignment.value.useValue().operand;
    if (operand.kind() == mir::MirOperandKind::Constant &&
        operand.constantValue().type != callee.resultType) {
      return false;
    }
    if (operand.kind() != mir::MirOperandKind::Constant &&
        (operand.place().projections().size() != 0 ||
         operand.place().rootType() != callee.resultType)) {
      return false;
    }
    auto lowered = lirOperandFor(operand, calleeResultCarrierValue);
    if (lowered == zc::none) { return false; }
    out.add(Statement::assign(calleeResultOrdinal, zc::mv(ZC_REQUIRE_NONNULL(lowered))));
    return true;
  };

  zc::Vector<Statement> calleeThenStatements;
  zc::Vector<Statement> calleeElseStatements;
  if (!lowerCalleeArm(*calleeThen, calleeThenStatements) ||
      !lowerCalleeArm(*calleeElse, calleeElseStatements)) {
    return zc::none;
  }

  if (calleeJoin->statements.size() != 0 ||
      calleeJoin->terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& calleeReturnValue = calleeJoin->terminator.returnValue().value;
  if (calleeReturnValue == zc::none) { return zc::none; }
  bool calleeReturnsResult = false;
  ZC_IF_SOME(value, calleeReturnValue) {
    calleeReturnsResult = value.kind() != mir::MirOperandKind::Constant &&
                          value.place().local() == calleeResult.id &&
                          value.place().projections().size() == 0;
  }
  if (!calleeReturnsResult) { return zc::none; }

  // Equality stride: lower the comparison rvalue from the entry block's Assign
  // statement so the LIR entry block can compute the temp before branching.
  // A bare-condition stride lowers the Use rvalue (bool parameter copy) instead.
  zc::Maybe<ComparisonOp> equalityOp;
  zc::Maybe<Operand> equalityLeft;
  zc::Maybe<Operand> equalityRight;
  zc::Maybe<Operand> bareConditionOperand;
  // Conjunctive stride: lower the guard comparison and the conjunction.
  zc::Maybe<ComparisonOp> guardOp;
  zc::Maybe<Operand> guardLeft;
  zc::Maybe<Operand> guardRight;
  zc::Maybe<Operand> conjLeft;
  zc::Maybe<Operand> conjRight;
  if (isConjunctiveStride) {
    // Guard comparison: guardTemp = Comparison(op, param, literal).
    const auto& guardAssign = calleeEntry.statements[2].assignmentValue();
    const auto& guardCmp = guardAssign.value.comparisonValue();
    auto operandCarrierFor = [&](const mir::MirOperand& operand) -> zc::Maybe<ValueType> {
      if (operand.kind() == mir::MirOperandKind::Constant) {
        return integerCarrierFor(operand.constantValue().type, semanticTypes);
      }
      return integerCarrierFor(operand.place().rootType(), semanticTypes);
    };
    auto gLeftCarrier = operandCarrierFor(guardCmp.left);
    auto gRightCarrier = operandCarrierFor(guardCmp.right);
    if (gLeftCarrier == zc::none || gRightCarrier == zc::none) { return zc::none; }
    auto lirGLeft = lirOperandFor(guardCmp.left, ZC_REQUIRE_NONNULL(gLeftCarrier));
    auto lirGRight = lirOperandFor(guardCmp.right, ZC_REQUIRE_NONNULL(gRightCarrier));
    if (lirGLeft == zc::none || lirGRight == zc::none) { return zc::none; }
    guardOp = lirComparisonOpFor(guardCmp, semanticTypes);
    guardLeft = zc::mv(lirGLeft);
    guardRight = zc::mv(lirGRight);
    // Conjunction: conjTemp = BitAnd(scrutinee, guardTemp).
    const auto& conjAssign = calleeEntry.statements[4].assignmentValue();
    const auto& conjArith = conjAssign.value.arithmeticValue();
    if (conjArith.op != mir::MirArithmeticOperator::BitAnd) { return zc::none; }
    auto cLeftCarrier = boolCarrierFor(conjArith.left.place().rootType(), semanticTypes);
    auto cRightCarrier = boolCarrierFor(conjArith.right.place().rootType(), semanticTypes);
    if (cLeftCarrier == zc::none || cRightCarrier == zc::none) { return zc::none; }
    auto lirCLeft = lirOperandFor(conjArith.left, ZC_REQUIRE_NONNULL(cLeftCarrier));
    auto lirCRight = lirOperandFor(conjArith.right, ZC_REQUIRE_NONNULL(cRightCarrier));
    if (lirCLeft == zc::none || lirCRight == zc::none) { return zc::none; }
    conjLeft = zc::mv(lirCLeft);
    conjRight = zc::mv(lirCRight);
  } else if (isEqualityStride) {
    const auto& tempAssign = calleeEntry.statements[2].assignmentValue();
    if (isBareCondition) {
      // Bare bool condition: the temp receives a copy of a bool parameter.
      auto conditionCarrier = boolCarrierFor(calleeTemp->type, semanticTypes);
      if (conditionCarrier == zc::none) { return zc::none; }
      bareConditionOperand =
          lirOperandFor(tempAssign.value.useValue().operand, ZC_REQUIRE_NONNULL(conditionCarrier));
      if (bareConditionOperand == zc::none) { return zc::none; }
    } else {
      const auto& comparison = tempAssign.value.comparisonValue();
      auto operandCarrierFor = [&](const mir::MirOperand& operand) -> zc::Maybe<ValueType> {
        if (operand.kind() == mir::MirOperandKind::Constant) {
          auto carrier = integerCarrierFor(operand.constantValue().type, semanticTypes);
          if (carrier == zc::none) {
            carrier = enumCarrierFor(operand.constantValue().type, semanticTypes);
          }
          return carrier;
        }
        auto carrier = integerCarrierFor(operand.place().rootType(), semanticTypes);
        if (carrier == zc::none) {
          carrier = enumCarrierFor(operand.place().rootType(), semanticTypes);
        }
        return carrier;
      };
      auto leftCarrier = operandCarrierFor(comparison.left);
      auto rightCarrier = operandCarrierFor(comparison.right);
      if (leftCarrier == zc::none || rightCarrier == zc::none) { return zc::none; }
      auto lirLeft = lirOperandFor(comparison.left, ZC_REQUIRE_NONNULL(leftCarrier));
      auto lirRight = lirOperandFor(comparison.right, ZC_REQUIRE_NONNULL(rightCarrier));
      if (lirLeft == zc::none || lirRight == zc::none) { return zc::none; }
      equalityOp = lirComparisonOpFor(comparison, semanticTypes);
      equalityLeft = zc::mv(lirLeft);
      equalityRight = zc::mv(lirRight);
    }
  }

  // Caller: the two-block call+return shape with a single constant argument
  // (same structure as lowerCallModuleWithArgument), or two constant arguments
  // for the conjunctive stride.
  if (caller.kind != mir::MirFunctionKind::Function || caller.locals.size() < 1 ||
      caller.blocks.size() != 2 || caller.resultType != callee.resultType) {
    return zc::none;
  }
  size_t callerParameterCount = 0;
  while (callerParameterCount < caller.locals.size() &&
         caller.locals[callerParameterCount].kind == mir::MirLocalKind::Parameter) {
    ++callerParameterCount;
  }
  const size_t callerTrailingCount = caller.locals.size() - callerParameterCount;

  const auto& callerEntry = caller.blocks[0];
  const auto* callerContinuation = mir::findCallContinuation(caller, callerEntry);
  if (callerContinuation == nullptr) { return zc::none; }
  if (callerEntry.terminator.kind() != mir::MirTerminatorKind::Call ||
      callerContinuation->terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& call = callerEntry.terminator.callValue();
  const size_t expectedArgumentCount = isConjunctiveStride ? 2 : 1;
  if (call.arguments.size() != expectedArgumentCount ||
      call.destination.projections().size() != 0 || call.normalTarget != callerContinuation->id ||
      call.unwindTarget != zc::none || !call.callee.isSourceFor(callee.owner)) {
    return zc::none;
  }

  zc::Vector<Operand> argumentOperands;
  for (size_t argIndex = 0; argIndex < call.arguments.size(); ++argIndex) {
    const auto& argument = call.arguments[argIndex];
    if (argument.kind() != mir::MirOperandKind::Constant) { return zc::none; }
    if (argument.constantValue().type != callee.locals[argIndex].type) { return zc::none; }
    auto argumentCarrier = boolCarrierFor(callee.locals[argIndex].type, semanticTypes);
    if (argumentCarrier == zc::none) {
      argumentCarrier = integerCarrierFor(callee.locals[argIndex].type, semanticTypes);
    }
    if (argumentCarrier == zc::none) {
      argumentCarrier = enumCarrierFor(callee.locals[argIndex].type, semanticTypes);
    }
    if (argumentCarrier == zc::none) { return zc::none; }
    auto lowered = lirOperandFor(argument, ZC_REQUIRE_NONNULL(argumentCarrier));
    if (lowered == zc::none) { return zc::none; }
    argumentOperands.add(zc::mv(ZC_ASSERT_NONNULL(lowered)));
  }

  const auto& callReturn = callerContinuation->terminator.returnValue().value;
  if (callReturn == zc::none) { return zc::none; }
  bool callerReturnsPlace = false;
  ZC_IF_SOME(value, callReturn) {
    callerReturnsPlace =
        value.kind() != mir::MirOperandKind::Constant && value.place().projections().size() == 0;
  }
  if (!callerReturnsPlace) { return zc::none; }

  struct CallerShape {
    uint32_t destinationOrdinal;
    uint32_t resultOrdinal;
    zc::Vector<Local> shapeLocals;
    zc::Vector<Statement> continuationStatements;
  };
  zc::Maybe<CallerShape> callerShape;

  if (callerTrailingCount == 1) {
    const auto& resultLocal = caller.locals[callerParameterCount];
    const auto& returnOperand = ZC_ASSERT_NONNULL(callReturn);
    if ((resultLocal.kind != mir::MirLocalKind::UserLocal &&
         resultLocal.kind != mir::MirLocalKind::FunctionResult) ||
        resultLocal.type != caller.resultType || callerEntry.statements.size() != 1 ||
        callerEntry.statements[0].kind() != mir::MirStatementKind::StorageLive ||
        callerEntry.statements[0].storageLocal() != resultLocal.id ||
        call.destination.local() != resultLocal.id || callerContinuation->statements.size() != 0 ||
        returnOperand.place().local() != resultLocal.id ||
        returnOperand.place().projections().size() != 0) {
      return zc::none;
    }
    zc::Vector<Local> shapeLocals;
    shapeLocals.add(Local(resultLocal.id.ordinal(), calleeResultCarrierValue));
    callerShape = CallerShape{
        call.destination.local().ordinal(), resultLocal.id.ordinal(), zc::mv(shapeLocals), {}};
  } else if (callerTrailingCount == 2) {
    const auto& temporaryLocal = caller.locals[callerParameterCount];
    const auto& resultLocal = caller.locals[callerParameterCount + 1];
    const auto& returnOperand = ZC_ASSERT_NONNULL(callReturn);
    if (temporaryLocal.kind != mir::MirLocalKind::Temporary ||
        resultLocal.kind != mir::MirLocalKind::FunctionResult ||
        temporaryLocal.type != caller.resultType || resultLocal.type != caller.resultType ||
        callerEntry.statements.size() != 1 ||
        callerEntry.statements[0].kind() != mir::MirStatementKind::StorageLive ||
        callerEntry.statements[0].storageLocal() != temporaryLocal.id ||
        call.destination.local() != temporaryLocal.id ||
        returnOperand.place().local() != resultLocal.id ||
        returnOperand.place().projections().size() != 0) {
      return zc::none;
    }
    if (callerContinuation->statements.size() != 3 ||
        callerContinuation->statements[0].kind() != mir::MirStatementKind::StorageLive ||
        callerContinuation->statements[0].storageLocal() != resultLocal.id ||
        callerContinuation->statements[1].kind() != mir::MirStatementKind::Assign ||
        callerContinuation->statements[2].kind() != mir::MirStatementKind::StorageDead ||
        callerContinuation->statements[2].storageLocal() != temporaryLocal.id) {
      return zc::none;
    }
    const auto& moveAssign = callerContinuation->statements[1].assignmentValue();
    if (moveAssign.initialization != mir::MirInitializationKind::Initialize ||
        moveAssign.destination.local() != resultLocal.id ||
        moveAssign.destination.projections().size() != 0 ||
        moveAssign.value.kind() != mir::MirRvalueKind::Use ||
        moveAssign.value.useValue().operand.kind() != mir::MirOperandKind::Move ||
        moveAssign.value.useValue().operand.place().local() != temporaryLocal.id ||
        moveAssign.value.useValue().operand.place().projections().size() != 0) {
      return zc::none;
    }
    zc::Vector<Local> shapeLocals;
    shapeLocals.add(Local(temporaryLocal.id.ordinal(), calleeResultCarrierValue));
    shapeLocals.add(Local(resultLocal.id.ordinal(), calleeResultCarrierValue));
    zc::Vector<Statement> loweredContinuation;
    loweredContinuation.add(Statement::assign(resultLocal.id.ordinal(),
                                              Operand::localUse(temporaryLocal.id.ordinal())));
    callerShape = CallerShape{call.destination.local().ordinal(), resultLocal.id.ordinal(),
                              zc::mv(shapeLocals), zc::mv(loweredContinuation)};
  } else {
    return zc::none;
  }
  if (callerShape == zc::none) { return zc::none; }
  auto& cs = ZC_ASSERT_NONNULL(callerShape);

  auto callerEntryId = LirBlockId::fromOrdinal(1);
  auto callerContId = LirBlockId::fromOrdinal(2);
  auto calleeEntryId = LirBlockId::fromOrdinal(1);
  auto calleeThenId = LirBlockId::fromOrdinal(2);
  auto calleeElseId = LirBlockId::fromOrdinal(3);
  auto calleeJoinId = LirBlockId::fromOrdinal(4);
  if (callerEntryId == zc::none || callerContId == zc::none || calleeEntryId == zc::none ||
      calleeThenId == zc::none || calleeElseId == zc::none || calleeJoinId == zc::none) {
    return zc::none;
  }

  zc::Vector<Function> functions;

  // Function 0: the caller. Its call targets function index 1 (the callee),
  // passes the constant arguments, stores the integer result into the
  // destination slot, and continues to the return.
  {
    zc::Vector<BasicBlock> callerBlocks;
    zc::Vector<Statement> entryStatements;
    auto callTerminator = Terminator::callFunction(
        /*calleeIndex=*/1, cs.destinationOrdinal, zc::mv(argumentOperands),
        ZC_REQUIRE_NONNULL(callerContId));
    if (callTerminator == zc::none) { return zc::none; }
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerEntryId), zc::mv(entryStatements),
                                ZC_REQUIRE_NONNULL(zc::mv(callTerminator))));
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerContId), zc::mv(cs.continuationStatements),
                                Terminator::returnLocal(cs.resultOrdinal)));
    zc::Vector<Local> parameters;
    for (size_t p = 0; p < callerParameterCount; ++p) {
      auto carrier = integerCarrierFor(caller.locals[p].type, semanticTypes);
      if (carrier == zc::none) { return zc::none; }
      parameters.add(Local(caller.locals[p].id.ordinal(), ZC_REQUIRE_NONNULL(carrier)));
    }
    functions.add(Function(caller.owner, moduleEntrySymbol(callerParameterCount),
                           calleeResultCarrierValue, zc::mv(parameters), zc::mv(cs.shapeLocals),
                           zc::mv(callerBlocks)));
  }

  // Function 1: the callee, a four-block conditional return (boolean,
  // equality, or conjunctive stride).
  {
    zc::Vector<BasicBlock> calleeBlocks;
    {
      zc::Vector<Statement> entryStatements;
      if (isConjunctiveStride) {
        // Guard comparison into guardTemp, then conjunction into conjTemp.
        entryStatements.add(Statement::compare(
            calleeTemp->id.ordinal(), ZC_REQUIRE_NONNULL(guardOp),
            zc::mv(ZC_REQUIRE_NONNULL(guardLeft)), zc::mv(ZC_REQUIRE_NONNULL(guardRight))));
        entryStatements.add(Statement::arithmetic(
            calleeConjTemp->id.ordinal(), ArithmeticOp::BitAnd,
            zc::mv(ZC_REQUIRE_NONNULL(conjLeft)), zc::mv(ZC_REQUIRE_NONNULL(conjRight))));
      } else if (isEqualityStride) {
        if (isBareCondition) {
          // Bare bool condition: copy the bool parameter into the temp.
          entryStatements.add(Statement::assign(calleeConditionOrdinal,
                                                zc::mv(ZC_REQUIRE_NONNULL(bareConditionOperand))));
        } else {
          entryStatements.add(Statement::compare(
              calleeConditionOrdinal, ZC_REQUIRE_NONNULL(equalityOp),
              zc::mv(ZC_REQUIRE_NONNULL(equalityLeft)), zc::mv(ZC_REQUIRE_NONNULL(equalityRight))));
        }
      }
      calleeBlocks.add(BasicBlock(
          ZC_REQUIRE_NONNULL(calleeEntryId), zc::mv(entryStatements),
          Terminator::condBranch(calleeConditionOrdinal, ZC_REQUIRE_NONNULL(calleeThenId),
                                 ZC_REQUIRE_NONNULL(calleeElseId))));
    }
    calleeBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(calleeThenId), zc::mv(calleeThenStatements),
                                Terminator::gotoBlock(ZC_REQUIRE_NONNULL(calleeJoinId))));
    calleeBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(calleeElseId), zc::mv(calleeElseStatements),
                                Terminator::gotoBlock(ZC_REQUIRE_NONNULL(calleeJoinId))));
    {
      zc::Vector<Statement> none;
      calleeBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(calleeJoinId), zc::mv(none),
                                  Terminator::returnLocal(calleeResultOrdinal)));
    }
    zc::Vector<Local> parameters;
    for (size_t i = 0; i < calleeParameterCount; ++i) {
      const auto& parameterLocal = callee.locals[i];
      zc::Maybe<ValueType> carrier = boolCarrierFor(parameterLocal.type, semanticTypes);
      if (carrier == zc::none) { carrier = integerCarrierFor(parameterLocal.type, semanticTypes); }
      if (carrier == zc::none) { carrier = enumCarrierFor(parameterLocal.type, semanticTypes); }
      if (carrier == zc::none) { return zc::none; }
      parameters.add(Local(parameterLocal.id.ordinal(), ZC_REQUIRE_NONNULL(carrier)));
    }
    zc::Vector<Local> locals;
    locals.add(Local(calleeResultOrdinal, calleeResultCarrierValue));
    if (isConjunctiveStride) {
      auto guardTempCarrier = boolCarrierFor(calleeTemp->type, semanticTypes);
      if (guardTempCarrier == zc::none) { return zc::none; }
      locals.add(Local(calleeTemp->id.ordinal(), ZC_REQUIRE_NONNULL(guardTempCarrier)));
      auto conjTempCarrier = boolCarrierFor(calleeConjTemp->type, semanticTypes);
      if (conjTempCarrier == zc::none) { return zc::none; }
      locals.add(Local(calleeConjTemp->id.ordinal(), ZC_REQUIRE_NONNULL(conjTempCarrier)));
    } else if (isEqualityStride) {
      auto tempCarrier = boolCarrierFor(calleeTemp->type, semanticTypes);
      if (tempCarrier == zc::none) { return zc::none; }
      locals.add(Local(calleeTemp->id.ordinal(), ZC_REQUIRE_NONNULL(tempCarrier)));
    }
    functions.add(Function(callee.owner, zc::heapString("zom.callee"), calleeResultCarrierValue,
                           zc::mv(parameters), zc::mv(locals), zc::mv(calleeBlocks)));
  }

  return Module(zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerCallModuleWithChainedConditionalCallee(
    const mir::MirFunction& caller, const mir::MirFunction& callee,
    const type::SemanticTypeStore& semanticTypes) {
  // Callee: the 2N+2-block chained conditional return shape produced by
  // buildChainedConditionalReturn (N >= 2 literal arms plus one default arm).
  // Locals are P parameters, one result, and N bool comparison temporaries.
  // Block layout (1-indexed ordinals):
  //   Block 2k+1 (k=0..N-1): entry k -- k=0 has StorageLive(result) plus
  //     StorageLive for every condition temp, then Assign(temp_k = Comparison);
  //     k>0 has just Assign(temp_k = Comparison). All entries end in SwitchInt.
  //   Block 2k+2 (k=0..N-1): then arm k -- Assign(result = literal_k), Goto join.
  //   Block 2N+1: else arm -- Assign(result = else_literal), Goto join.
  //   Block 2N+2: join -- Return(result).
  if (callee.kind != mir::MirFunctionKind::Function || callee.sourceScopes.size() != 1 ||
      callee.blocks.size() < 6 || callee.blocks.size() % 2 != 0) {
    return zc::none;
  }
  const size_t armCount = (callee.blocks.size() - 2) / 2;
  size_t calleeParameterCount = 0;
  while (calleeParameterCount < callee.locals.size() &&
         callee.locals[calleeParameterCount].kind == mir::MirLocalKind::Parameter) {
    ++calleeParameterCount;
  }
  if (callee.locals.size() != calleeParameterCount + 1 + armCount) { return zc::none; }
  const auto& calleeResult = callee.locals[calleeParameterCount];
  if (calleeResult.kind != mir::MirLocalKind::FunctionResult ||
      calleeResult.type != callee.resultType) {
    return zc::none;
  }
  for (size_t i = 0; i < calleeParameterCount; ++i) {
    if (callee.locals[i].kind != mir::MirLocalKind::Parameter) { return zc::none; }
  }
  for (size_t i = 0; i < armCount; ++i) {
    if (callee.locals[calleeParameterCount + 1 + i].kind != mir::MirLocalKind::Temporary) {
      return zc::none;
    }
  }
  auto calleeResultCarrier = integerCarrierFor(callee.resultType, semanticTypes);
  if (calleeResultCarrier == zc::none) { return zc::none; }
  const auto calleeResultCarrierValue = ZC_REQUIRE_NONNULL(calleeResultCarrier);
  const uint32_t calleeResultOrdinal = calleeResult.id.ordinal();
  const uint32_t joinBlockOrdinal = static_cast<uint32_t>(2 * armCount + 2);

  struct ArmData {
    ComparisonOp op;
    Operand left;
    Operand right;
    uint32_t tempOrdinal;
    uint32_t thenBlockOrdinal;
    uint32_t elseBlockOrdinal;
    Operand thenLiteral;
  };
  zc::Vector<ArmData> arms;

  // Resolve the chained-conditional CFG structurally: each entry block is a
  // SwitchInt whose true arm targets its then block and whose false arm chains
  // to the next entry (or the else block). The first entry is blocks[0].
  const mir::MirBasicBlock* chainEntry = &callee.blocks[0];
  for (size_t k = 0; k < armCount; ++k) {
    const auto* entryBlock = chainEntry;
    if (entryBlock == nullptr) { return zc::none; }
    const auto& tempLocal = callee.locals[calleeParameterCount + 1 + k];

    // Entry block: k=0 has StorageLive(result) + StorageLive for every
    // condition temp + Assign(temp_0, ...); k>0 has just Assign(temp_k, ...).
    const size_t expectedStatements = (k == 0) ? 2 + armCount : 1;
    if (entryBlock->statements.size() != expectedStatements) { return zc::none; }
    size_t stmtIndex = 0;
    if (k == 0) {
      if (entryBlock->statements[0].kind() != mir::MirStatementKind::StorageLive ||
          entryBlock->statements[0].storageLocal() != calleeResult.id) {
        return zc::none;
      }
      for (size_t t = 0; t < armCount; ++t) {
        if (entryBlock->statements[1 + t].kind() != mir::MirStatementKind::StorageLive ||
            entryBlock->statements[1 + t].storageLocal() !=
                callee.locals[calleeParameterCount + 1 + t].id) {
          return zc::none;
        }
      }
      stmtIndex = 1 + armCount;
    }
    const auto& tempAssign = entryBlock->statements[stmtIndex].assignmentValue();
    if (tempAssign.destination.local() != tempLocal.id ||
        tempAssign.destination.projections().size() != 0 ||
        tempAssign.value.kind() != mir::MirRvalueKind::Comparison) {
      return zc::none;
    }
    if (entryBlock->terminator.kind() != mir::MirTerminatorKind::SwitchInt) { return zc::none; }
    const auto& switchInt = entryBlock->terminator.switchIntValue();
    if (switchInt.discriminant.kind() != mir::MirOperandKind::Copy ||
        switchInt.discriminant.place().local() != tempLocal.id ||
        switchInt.discriminant.place().projections().size() != 0 || switchInt.arms.size() != 2) {
      return zc::none;
    }
    const uint32_t thenOrdinal = switchInt.arms[0].target.ordinal();
    const uint32_t elseOrdinal = switchInt.arms[1].target.ordinal();
    if (switchInt.defaultTarget.ordinal() != elseOrdinal) { return zc::none; }
    const auto* thenBlock = mir::findBlockById(callee, switchInt.arms[0].target);
    if (thenBlock == nullptr) { return zc::none; }
    // Follow the false-arm chain to the next entry (or the else block).
    chainEntry = mir::findBlockById(callee, switchInt.arms[1].target);
    if (chainEntry == nullptr) { return zc::none; }

    // Lower the comparison operands.
    const auto& comparison = tempAssign.value.comparisonValue();
    auto operandCarrierFor = [&](const mir::MirOperand& operand) -> zc::Maybe<ValueType> {
      if (operand.kind() == mir::MirOperandKind::Constant) {
        auto carrier = integerCarrierFor(operand.constantValue().type, semanticTypes);
        if (carrier == zc::none) {
          carrier = enumCarrierFor(operand.constantValue().type, semanticTypes);
        }
        return carrier;
      }
      auto carrier = integerCarrierFor(operand.place().rootType(), semanticTypes);
      if (carrier == zc::none) {
        carrier = enumCarrierFor(operand.place().rootType(), semanticTypes);
      }
      return carrier;
    };
    auto leftCarrier = operandCarrierFor(comparison.left);
    auto rightCarrier = operandCarrierFor(comparison.right);
    if (leftCarrier == zc::none || rightCarrier == zc::none) { return zc::none; }
    auto lirLeft = lirOperandFor(comparison.left, ZC_REQUIRE_NONNULL(leftCarrier));
    auto lirRight = lirOperandFor(comparison.right, ZC_REQUIRE_NONNULL(rightCarrier));
    if (lirLeft == zc::none || lirRight == zc::none) { return zc::none; }

    // Then block: Assign(result = Use(constant)), Goto(join).
    if (thenBlock->statements.size() != 1 ||
        thenBlock->statements[0].kind() != mir::MirStatementKind::Assign ||
        thenBlock->terminator.kind() != mir::MirTerminatorKind::Goto ||
        thenBlock->terminator.gotoValue().target.ordinal() != joinBlockOrdinal) {
      return zc::none;
    }
    const auto& thenAssign = thenBlock->statements[0].assignmentValue();
    if (thenAssign.destination.local() != calleeResult.id ||
        thenAssign.destination.projections().size() != 0 ||
        thenAssign.value.kind() != mir::MirRvalueKind::Use ||
        thenAssign.value.useValue().operand.kind() != mir::MirOperandKind::Constant) {
      return zc::none;
    }
    auto thenLiteral = lirOperandFor(thenAssign.value.useValue().operand, calleeResultCarrierValue);
    if (thenLiteral == zc::none) { return zc::none; }

    arms.add(ArmData{lirComparisonOpFor(comparison, semanticTypes),
                     zc::mv(ZC_ASSERT_NONNULL(lirLeft)), zc::mv(ZC_ASSERT_NONNULL(lirRight)),
                     tempLocal.id.ordinal(), thenOrdinal, elseOrdinal,
                     zc::mv(ZC_ASSERT_NONNULL(thenLiteral))});
  }

  // Else block: Assign(result = Use(constant)), Goto(join).
  const auto* elseBlock = chainEntry;
  if (elseBlock->statements.size() != 1 ||
      elseBlock->statements[0].kind() != mir::MirStatementKind::Assign ||
      elseBlock->terminator.kind() != mir::MirTerminatorKind::Goto ||
      elseBlock->terminator.gotoValue().target.ordinal() != joinBlockOrdinal) {
    return zc::none;
  }
  const auto& elseAssign = elseBlock->statements[0].assignmentValue();
  if (elseAssign.destination.local() != calleeResult.id ||
      elseAssign.destination.projections().size() != 0 ||
      elseAssign.value.kind() != mir::MirRvalueKind::Use ||
      elseAssign.value.useValue().operand.kind() != mir::MirOperandKind::Constant) {
    return zc::none;
  }
  auto elseLiteral = lirOperandFor(elseAssign.value.useValue().operand, calleeResultCarrierValue);
  if (elseLiteral == zc::none) { return zc::none; }

  // Join block: Return(result).
  const auto* joinBlock = mir::findBlockById(callee, elseBlock->terminator.gotoValue().target);
  if (joinBlock == nullptr) { return zc::none; }
  if (joinBlock->statements.size() != 0 ||
      joinBlock->terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& joinReturnValue = joinBlock->terminator.returnValue().value;
  if (joinReturnValue == zc::none) { return zc::none; }
  bool joinReturnsResult = false;
  ZC_IF_SOME(value, joinReturnValue) {
    joinReturnsResult = value.kind() != mir::MirOperandKind::Constant &&
                        value.place().local() == calleeResult.id &&
                        value.place().projections().size() == 0;
  }
  if (!joinReturnsResult) { return zc::none; }

  // Caller: the two-block call+return shape (same structure as
  // lowerCallModuleWithConditionalCallee).
  if (caller.kind != mir::MirFunctionKind::Function || caller.locals.size() < 1 ||
      caller.blocks.size() != 2 || caller.resultType != callee.resultType) {
    return zc::none;
  }
  size_t callerParameterCount = 0;
  while (callerParameterCount < caller.locals.size() &&
         caller.locals[callerParameterCount].kind == mir::MirLocalKind::Parameter) {
    ++callerParameterCount;
  }
  const size_t callerTrailingCount = caller.locals.size() - callerParameterCount;

  const auto& callerEntry = caller.blocks[0];
  const auto* callerContinuation = mir::findCallContinuation(caller, callerEntry);
  if (callerContinuation == nullptr) { return zc::none; }
  if (callerEntry.terminator.kind() != mir::MirTerminatorKind::Call ||
      callerContinuation->terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& call = callerEntry.terminator.callValue();
  if (call.arguments.size() != 1 || call.destination.projections().size() != 0 ||
      call.normalTarget != callerContinuation->id || call.unwindTarget != zc::none ||
      !call.callee.isSourceFor(callee.owner)) {
    return zc::none;
  }

  const auto& argument = call.arguments[0];
  if (argument.kind() != mir::MirOperandKind::Constant) { return zc::none; }
  if (argument.constantValue().type != callee.locals[0].type) { return zc::none; }
  auto argumentCarrier = integerCarrierFor(callee.locals[0].type, semanticTypes);
  if (argumentCarrier == zc::none) {
    argumentCarrier = enumCarrierFor(callee.locals[0].type, semanticTypes);
  }
  if (argumentCarrier == zc::none) { return zc::none; }
  auto loweredArgument = lirOperandFor(argument, ZC_REQUIRE_NONNULL(argumentCarrier));
  if (loweredArgument == zc::none) { return zc::none; }
  zc::Vector<Operand> argumentOperands;
  argumentOperands.add(zc::mv(ZC_ASSERT_NONNULL(loweredArgument)));

  const auto& callReturn = callerContinuation->terminator.returnValue().value;
  if (callReturn == zc::none) { return zc::none; }
  bool callerReturnsPlace = false;
  ZC_IF_SOME(value, callReturn) {
    callerReturnsPlace =
        value.kind() != mir::MirOperandKind::Constant && value.place().projections().size() == 0;
  }
  if (!callerReturnsPlace) { return zc::none; }

  struct CallerShape {
    uint32_t destinationOrdinal;
    uint32_t resultOrdinal;
    zc::Vector<Local> shapeLocals;
    zc::Vector<Statement> continuationStatements;
  };
  zc::Maybe<CallerShape> callerShape;

  if (callerTrailingCount == 1) {
    const auto& resultLocal = caller.locals[callerParameterCount];
    const auto& returnOperand = ZC_ASSERT_NONNULL(callReturn);
    if ((resultLocal.kind != mir::MirLocalKind::UserLocal &&
         resultLocal.kind != mir::MirLocalKind::FunctionResult) ||
        resultLocal.type != caller.resultType || callerEntry.statements.size() != 1 ||
        callerEntry.statements[0].kind() != mir::MirStatementKind::StorageLive ||
        callerEntry.statements[0].storageLocal() != resultLocal.id ||
        call.destination.local() != resultLocal.id || callerContinuation->statements.size() != 0 ||
        returnOperand.place().local() != resultLocal.id ||
        returnOperand.place().projections().size() != 0) {
      return zc::none;
    }
    zc::Vector<Local> shapeLocals;
    shapeLocals.add(Local(resultLocal.id.ordinal(), calleeResultCarrierValue));
    callerShape = CallerShape{
        call.destination.local().ordinal(), resultLocal.id.ordinal(), zc::mv(shapeLocals), {}};
  } else if (callerTrailingCount == 2) {
    const auto& temporaryLocal = caller.locals[callerParameterCount];
    const auto& resultLocal = caller.locals[callerParameterCount + 1];
    const auto& returnOperand = ZC_ASSERT_NONNULL(callReturn);
    if (temporaryLocal.kind != mir::MirLocalKind::Temporary ||
        resultLocal.kind != mir::MirLocalKind::FunctionResult ||
        temporaryLocal.type != caller.resultType || resultLocal.type != caller.resultType ||
        callerEntry.statements.size() != 1 ||
        callerEntry.statements[0].kind() != mir::MirStatementKind::StorageLive ||
        callerEntry.statements[0].storageLocal() != temporaryLocal.id ||
        call.destination.local() != temporaryLocal.id ||
        returnOperand.place().local() != resultLocal.id ||
        returnOperand.place().projections().size() != 0) {
      return zc::none;
    }
    if (callerContinuation->statements.size() != 3 ||
        callerContinuation->statements[0].kind() != mir::MirStatementKind::StorageLive ||
        callerContinuation->statements[0].storageLocal() != resultLocal.id ||
        callerContinuation->statements[1].kind() != mir::MirStatementKind::Assign ||
        callerContinuation->statements[2].kind() != mir::MirStatementKind::StorageDead ||
        callerContinuation->statements[2].storageLocal() != temporaryLocal.id) {
      return zc::none;
    }
    const auto& moveAssign = callerContinuation->statements[1].assignmentValue();
    if (moveAssign.initialization != mir::MirInitializationKind::Initialize ||
        moveAssign.destination.local() != resultLocal.id ||
        moveAssign.destination.projections().size() != 0 ||
        moveAssign.value.kind() != mir::MirRvalueKind::Use ||
        moveAssign.value.useValue().operand.kind() != mir::MirOperandKind::Move ||
        moveAssign.value.useValue().operand.place().local() != temporaryLocal.id ||
        moveAssign.value.useValue().operand.place().projections().size() != 0) {
      return zc::none;
    }
    zc::Vector<Local> shapeLocals;
    shapeLocals.add(Local(temporaryLocal.id.ordinal(), calleeResultCarrierValue));
    shapeLocals.add(Local(resultLocal.id.ordinal(), calleeResultCarrierValue));
    zc::Vector<Statement> loweredContinuation;
    loweredContinuation.add(Statement::assign(resultLocal.id.ordinal(),
                                              Operand::localUse(temporaryLocal.id.ordinal())));
    callerShape = CallerShape{call.destination.local().ordinal(), resultLocal.id.ordinal(),
                              zc::mv(shapeLocals), zc::mv(loweredContinuation)};
  } else {
    return zc::none;
  }
  if (callerShape == zc::none) { return zc::none; }
  auto& cs = ZC_ASSERT_NONNULL(callerShape);

  auto callerEntryId = LirBlockId::fromOrdinal(1);
  auto callerContId = LirBlockId::fromOrdinal(2);
  if (callerEntryId == zc::none || callerContId == zc::none) { return zc::none; }

  zc::Vector<Function> functions;

  // Function 0: the caller.
  {
    zc::Vector<BasicBlock> callerBlocks;
    zc::Vector<Statement> entryStatements;
    auto callTerminator = Terminator::callFunction(
        /*calleeIndex=*/1, cs.destinationOrdinal, zc::mv(argumentOperands),
        ZC_REQUIRE_NONNULL(callerContId));
    if (callTerminator == zc::none) { return zc::none; }
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerEntryId), zc::mv(entryStatements),
                                ZC_REQUIRE_NONNULL(zc::mv(callTerminator))));
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerContId), zc::mv(cs.continuationStatements),
                                Terminator::returnLocal(cs.resultOrdinal)));
    zc::Vector<Local> parameters;
    for (size_t p = 0; p < callerParameterCount; ++p) {
      auto carrier = integerCarrierFor(caller.locals[p].type, semanticTypes);
      if (carrier == zc::none) { return zc::none; }
      parameters.add(Local(caller.locals[p].id.ordinal(), ZC_REQUIRE_NONNULL(carrier)));
    }
    functions.add(Function(caller.owner, moduleEntrySymbol(callerParameterCount),
                           calleeResultCarrierValue, zc::mv(parameters), zc::mv(cs.shapeLocals),
                           zc::mv(callerBlocks)));
  }

  // Function 1: the callee, a 2N+2-block chained conditional return.
  {
    zc::Vector<BasicBlock> calleeBlocks;
    for (size_t k = 0; k < armCount; ++k) {
      // Non-const so the arm's Operand members can be moved into the callee's
      // statements; each arm is consumed in exactly one iteration.
      auto& arm = arms[k];
      auto entryId = LirBlockId::fromOrdinal(arm.thenBlockOrdinal - 1);
      auto thenId = LirBlockId::fromOrdinal(arm.thenBlockOrdinal);
      auto elseId = LirBlockId::fromOrdinal(arm.elseBlockOrdinal);
      if (entryId == zc::none || thenId == zc::none || elseId == zc::none) { return zc::none; }
      zc::Vector<Statement> entryStatements;
      entryStatements.add(
          Statement::compare(arm.tempOrdinal, arm.op, zc::mv(arm.left), zc::mv(arm.right)));
      calleeBlocks.add(
          BasicBlock(ZC_REQUIRE_NONNULL(entryId), zc::mv(entryStatements),
                     Terminator::condBranch(arm.tempOrdinal, ZC_REQUIRE_NONNULL(thenId),
                                            ZC_REQUIRE_NONNULL(elseId))));
      zc::Vector<Statement> thenStatements;
      thenStatements.add(Statement::assign(calleeResultOrdinal, zc::mv(arm.thenLiteral)));
      auto joinId = LirBlockId::fromOrdinal(joinBlockOrdinal);
      if (joinId == zc::none) { return zc::none; }
      calleeBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(thenId), zc::mv(thenStatements),
                                  Terminator::gotoBlock(ZC_REQUIRE_NONNULL(joinId))));
    }
    // Else arm.
    {
      auto elseId = LirBlockId::fromOrdinal(2 * armCount + 1);
      auto joinId = LirBlockId::fromOrdinal(joinBlockOrdinal);
      if (elseId == zc::none || joinId == zc::none) { return zc::none; }
      zc::Vector<Statement> elseStatements;
      elseStatements.add(
          Statement::assign(calleeResultOrdinal, zc::mv(ZC_ASSERT_NONNULL(elseLiteral))));
      calleeBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(elseId), zc::mv(elseStatements),
                                  Terminator::gotoBlock(ZC_REQUIRE_NONNULL(joinId))));
    }
    // Join block.
    {
      auto joinId = LirBlockId::fromOrdinal(joinBlockOrdinal);
      if (joinId == zc::none) { return zc::none; }
      zc::Vector<Statement> none;
      calleeBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(joinId), zc::mv(none),
                                  Terminator::returnLocal(calleeResultOrdinal)));
    }
    zc::Vector<Local> parameters;
    for (size_t i = 0; i < calleeParameterCount; ++i) {
      const auto& parameterLocal = callee.locals[i];
      auto carrier = integerCarrierFor(parameterLocal.type, semanticTypes);
      if (carrier == zc::none) { carrier = enumCarrierFor(parameterLocal.type, semanticTypes); }
      if (carrier == zc::none) { return zc::none; }
      parameters.add(Local(parameterLocal.id.ordinal(), ZC_REQUIRE_NONNULL(carrier)));
    }
    zc::Vector<Local> locals;
    locals.add(Local(calleeResultOrdinal, calleeResultCarrierValue));
    for (size_t i = 0; i < armCount; ++i) {
      auto tempCarrier =
          boolCarrierFor(callee.locals[calleeParameterCount + 1 + i].type, semanticTypes);
      if (tempCarrier == zc::none) { return zc::none; }
      locals.add(Local(callee.locals[calleeParameterCount + 1 + i].id.ordinal(),
                       ZC_REQUIRE_NONNULL(tempCarrier)));
    }
    functions.add(Function(callee.owner, zc::heapString("zom.callee"), calleeResultCarrierValue,
                           zc::mv(parameters), zc::mv(locals), zc::mv(calleeBlocks)));
  }

  return Module(zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerByValueAggregateCallModule(
    const mir::MirFunction& caller, const mir::MirFunction& callee,
    const type::SemanticTypeStore& semanticTypes) {
  // ---- Callee: one struct Parameter local, single block returning one field.
  if (callee.kind != mir::MirFunctionKind::Function || callee.locals.size() != 1 ||
      callee.blocks.size() != 1) {
    return zc::none;
  }
  const auto& calleeParameter = callee.locals[0];
  if (callee.kind != mir::MirFunctionKind::Function ||
      calleeParameter.kind != mir::MirLocalKind::Parameter) {
    return zc::none;
  }
  auto resultCarrier = integerCarrierFor(callee.resultType, semanticTypes);
  if (resultCarrier == zc::none) { return zc::none; }
  const auto resultCarrierValue = ZC_REQUIRE_NONNULL(resultCarrier);
  const auto& calleeBlock = callee.blocks[0];
  if (calleeBlock.statements.size() != 0 ||
      calleeBlock.terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& calleeReturn = calleeBlock.terminator.returnValue().value;
  if (calleeReturn == zc::none) { return zc::none; }
  zc::Maybe<identity::DefId> projectedField;
  ZC_IF_SOME(value, calleeReturn) {
    if (value.kind() == mir::MirOperandKind::Constant ||
        value.place().local() != calleeParameter.id || value.place().projections().size() != 1 ||
        value.place().rootType() != calleeParameter.type ||
        value.place().resultType() != callee.resultType) {
      return zc::none;
    }
    const auto& projection = value.place().projections()[0];
    if (projection.kind() != mir::MirProjectionKind::Field ||
        projection.inputType() != calleeParameter.type ||
        projection.resultType() != callee.resultType) {
      return zc::none;
    }
    projectedField = projection.fieldValue().field;
  }
  if (projectedField == zc::none) { return zc::none; }
  const auto projected = ZC_REQUIRE_NONNULL(projectedField);

  // ---- Caller: one aggregate UserLocal and one result Temporary.
  if (caller.kind != mir::MirFunctionKind::Function || caller.locals.size() != 2 ||
      caller.blocks.size() != 2 || caller.resultType != callee.resultType) {
    return zc::none;
  }
  const auto& aggregateLocal = caller.locals[0];
  const auto& resultLocal = caller.locals[1];
  if (aggregateLocal.kind != mir::MirLocalKind::UserLocal ||
      aggregateLocal.type != calleeParameter.type ||
      resultLocal.kind != mir::MirLocalKind::Temporary || resultLocal.type != caller.resultType) {
    return zc::none;
  }
  const auto& entry = caller.blocks[0];
  const auto* continuation = mir::findCallContinuation(caller, entry);
  if (continuation == nullptr) { return zc::none; }
  if (entry.statements.size() != 3 ||
      entry.statements[0].kind() != mir::MirStatementKind::StorageLive ||
      entry.statements[0].storageLocal() != aggregateLocal.id ||
      entry.statements[1].kind() != mir::MirStatementKind::Assign ||
      entry.statements[2].kind() != mir::MirStatementKind::StorageLive ||
      entry.statements[2].storageLocal() != resultLocal.id ||
      entry.terminator.kind() != mir::MirTerminatorKind::Call ||
      continuation->statements.size() != 0 ||
      continuation->terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& aggregateAssign = entry.statements[1].assignmentValue();
  if (aggregateAssign.destination.local() != aggregateLocal.id ||
      aggregateAssign.destination.projections().size() != 0 ||
      aggregateAssign.value.kind() != mir::MirRvalueKind::NominalAggregate) {
    return zc::none;
  }
  const auto& aggregate = aggregateAssign.value.nominalAggregateValue();
  if (aggregate.type != aggregateLocal.type || aggregate.elements.size() < 2) { return zc::none; }
  // Defense in depth: the checker rejects a repeated property name before facts
  // are published, but two elements must never collapse to one projected slot
  // (last-wins) here either.
  zc::HashSet<identity::DefId> fields;
  fields.reserve(aggregate.elements.size());
  for (const auto& element : aggregate.elements) {
    if (fields.contains(element.field)) { return zc::none; }
    fields.insert(element.field);
  }
  const auto& call = entry.terminator.callValue();
  if (call.arguments.size() != 1 || call.destination.local() != resultLocal.id ||
      call.destination.projections().size() != 0 || call.normalTarget != continuation->id ||
      call.unwindTarget != zc::none || !call.callee.isSourceFor(callee.owner)) {
    return zc::none;
  }
  const auto& callArgument = call.arguments[0];
  if (callArgument.kind() == mir::MirOperandKind::Constant ||
      callArgument.place().local() != aggregateLocal.id ||
      callArgument.place().projections().size() != 0 ||
      callArgument.place().rootType() != aggregateLocal.type ||
      callArgument.place().resultType() != aggregateLocal.type) {
    return zc::none;
  }
  const auto& continuationReturn = continuation->terminator.returnValue().value;
  if (continuationReturn == zc::none) { return zc::none; }
  ZC_IF_SOME(value, continuationReturn) {
    if (value.kind() == mir::MirOperandKind::Constant || value.place().local() != resultLocal.id ||
        value.place().projections().size() != 0) {
      return zc::none;
    }
  }

  // ---- Flatten the aggregate into ordered integer call arguments and resolve
  // the callee's projected field to its parameter-slot ordinal. The aggregate
  // element order is the admitted slice's only field ordering.
  zc::Vector<Operand> argumentOperands;
  zc::Maybe<uint32_t> projectedSlotOrdinal;
  for (size_t index = 0; index < aggregate.elements.size(); ++index) {
    const auto& element = aggregate.elements[index];
    const auto& elementOperand = element.operand;
    if (elementOperand.kind() != mir::MirOperandKind::Constant) { return zc::none; }
    auto elementCarrier = integerCarrierFor(elementOperand.constantValue().type, semanticTypes);
    if (elementCarrier == zc::none ||
        ZC_REQUIRE_NONNULL(elementCarrier).integerWidth() != resultCarrierValue.integerWidth()) {
      return zc::none;
    }
    auto lowered = lirOperandFor(elementOperand, resultCarrierValue);
    if (lowered == zc::none) { return zc::none; }
    argumentOperands.add(zc::mv(ZC_REQUIRE_NONNULL(lowered)));
    if (element.field == projected) { projectedSlotOrdinal = index + 1; }
  }
  if (projectedSlotOrdinal == zc::none) { return zc::none; }
  const uint32_t projectedOrdinal = ZC_REQUIRE_NONNULL(projectedSlotOrdinal);

  auto callerEntryId = LirBlockId::fromOrdinal(1);
  auto callerContId = LirBlockId::fromOrdinal(2);
  auto calleeEntryId = LirBlockId::fromOrdinal(1);
  if (callerEntryId == zc::none || callerContId == zc::none || calleeEntryId == zc::none) {
    return zc::none;
  }

  zc::Vector<Function> functions;
  // Function 0: the runnable entry. The aggregate local folds into the call's
  // constant arguments and is dropped; the result temporary is renumbered to the
  // sole dense body-local slot (ordinal 1) and is the call destination and
  // return slot.
  {
    constexpr uint32_t lirResultOrdinal = 1;
    zc::Vector<BasicBlock> callerBlocks;
    zc::Vector<Statement> entryStatements;
    auto callTerminator = Terminator::callFunction(
        /*calleeIndex=*/1, lirResultOrdinal, zc::mv(argumentOperands),
        ZC_REQUIRE_NONNULL(callerContId));
    if (callTerminator == zc::none) { return zc::none; }
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerEntryId), zc::mv(entryStatements),
                                ZC_REQUIRE_NONNULL(zc::mv(callTerminator))));
    zc::Vector<Statement> continuationStatements;
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerContId), zc::mv(continuationStatements),
                                Terminator::returnLocal(lirResultOrdinal)));
    zc::Vector<Local> noParameters;
    zc::Vector<Local> locals;
    locals.add(Local(lirResultOrdinal, resultCarrierValue));
    functions.add(Function(caller.owner, zc::heapString("zom.module_init"), resultCarrierValue,
                           zc::mv(noParameters), zc::mv(locals), zc::mv(callerBlocks)));
  }
  // Function 1: the callee with one integer parameter slot per flattened struct
  // field, returning the projected field's slot.
  {
    zc::Vector<BasicBlock> calleeBlocks;
    calleeBlocks.add(
        BasicBlock(ZC_REQUIRE_NONNULL(calleeEntryId), Terminator::returnLocal(projectedOrdinal)));
    zc::Vector<Local> parameters;
    for (size_t index = 0; index < aggregate.elements.size(); ++index) {
      parameters.add(Local(static_cast<uint32_t>(index + 1), resultCarrierValue));
    }
    zc::Vector<Local> locals;
    functions.add(Function(callee.owner, zc::heapString("zom.callee"), resultCarrierValue,
                           zc::mv(parameters), zc::mv(locals), zc::mv(calleeBlocks)));
  }

  return Module(zc::mv(functions));
}

namespace {
/// \brief Lowers the shared scalar-body callee shape: one block with one or
/// two leading parameter locals whose body either returns one parameter
/// directly (the identity capture) or computes an admitted Use/Arithmetic/
/// Comparison value over the parameters and body locals (the two-capture
/// arithmetic closure). Parameter carriers are supplied per position; body
/// locals and the result all ride resultCarrier.
zc::Maybe<Function> lowerScalarBodyCalleeFunction(
    const mir::MirFunction& callee, size_t parameterCount, const ValueType& resultCarrier,
    const zc::ArrayPtr<const ValueType> parameterCarriers,
    const type::SemanticTypeStore& semanticTypes) {
  // The result carrier is independent of the parameter carriers: an arithmetic
  // body shares one carrier, but a relational comparison body returns a boolean
  // over integer parameters. Carrier consistency is enforced per role below:
  // the identity branch requires the returned parameter to carry the result
  // type, while the body branch requires every body local and the returned
  // local to carry the result type.
  if (callee.kind != mir::MirFunctionKind::Function || callee.sourceScopes.size() != 1 ||
      callee.blocks.size() != 1 || callee.locals.size() < 1 || parameterCount < 1 ||
      parameterCount > kMaxCallArguments || parameterCount != parameterCarriers.size()) {
    return zc::none;
  }
  const auto& calleeBlock = callee.blocks[0];
  if (calleeBlock.terminator.kind() != mir::MirTerminatorKind::Return) { return zc::none; }
  for (size_t index = 0; index < parameterCount; ++index) {
    if (callee.locals[index].kind != mir::MirLocalKind::Parameter) { return zc::none; }
  }
  for (size_t index = parameterCount; index < callee.locals.size(); ++index) {
    const auto kind = callee.locals[index].kind;
    if (kind != mir::MirLocalKind::UserLocal && kind != mir::MirLocalKind::Temporary &&
        kind != mir::MirLocalKind::FunctionResult) {
      return zc::none;
    }
    auto bodyCarrier = integerCarrierFor(callee.locals[index].type, semanticTypes);
    if (bodyCarrier == zc::none) {
      bodyCarrier = boolCarrierFor(callee.locals[index].type, semanticTypes);
    }
    if (bodyCarrier == zc::none || ZC_REQUIRE_NONNULL(bodyCarrier) != resultCarrier) {
      return zc::none;
    }
  }
  const auto& calleeReturnValue = calleeBlock.terminator.returnValue().value;
  if (calleeReturnValue == zc::none) { return zc::none; }
  const size_t calleeBodyCount = callee.locals.size() - parameterCount;
  zc::Vector<Statement> calleeStatements;
  uint32_t calleeReturnOrdinal = callee.locals[0].id.ordinal();
  if (calleeBodyCount == 0) {
    // Identity callee: an empty block returning one parameter slot.
    if (calleeBlock.statements.size() != 0) { return zc::none; }
    ZC_IF_SOME(value, calleeReturnValue) {
      if (value.kind() == mir::MirOperandKind::Constant ||
          value.place().projections().size() != 0) {
        return zc::none;
      }
      bool namesParameter = false;
      for (size_t index = 0; index < parameterCount; ++index) {
        if (value.place().local() == callee.locals[index].id &&
            callee.locals[index].type == callee.resultType) {
          namesParameter = true;
          calleeReturnOrdinal = callee.locals[index].id.ordinal();
          break;
        }
      }
      if (!namesParameter) { return zc::none; }
    }
  } else {
    // Use/arithmetic callee body: each body local has a StorageLive plus an
    // initializing Assign of a Use/Arithmetic/Comparison rvalue, and the
    // terminator returns the last body local.
    if (calleeBlock.statements.size() != calleeBodyCount * 2) { return zc::none; }
    auto leafOperand = [&](const mir::MirOperand& operand) -> zc::Maybe<Operand> {
      if (operand.kind() == mir::MirOperandKind::Constant) {
        return lirOperandFor(operand, resultCarrier);
      }
      if (operand.place().projections().size() != 0) { return zc::none; }
      const uint32_t ordinal = operand.place().local().ordinal();
      if (ordinal >= 1 && ordinal <= parameterCount) {
        if (operand.place().rootType() != callee.locals[ordinal - 1].type) { return zc::none; }
        return Operand::localUse(ordinal);
      }
      bool declared = false;
      for (size_t index = parameterCount; index < callee.locals.size(); ++index) {
        if (callee.locals[index].id.ordinal() == ordinal) {
          declared = true;
          break;
        }
      }
      if (!declared) { return zc::none; }
      return Operand::localUse(ordinal);
    };
    for (size_t index = 0; index < calleeBodyCount; ++index) {
      const auto& localDecl = callee.locals[parameterCount + index];
      const auto& liveStatement = calleeBlock.statements[2 * index];
      const auto& assignStatement = calleeBlock.statements[2 * index + 1];
      if (liveStatement.kind() != mir::MirStatementKind::StorageLive ||
          liveStatement.storageLocal() != localDecl.id ||
          assignStatement.kind() != mir::MirStatementKind::Assign) {
        return zc::none;
      }
      const auto& assignment = assignStatement.assignmentValue();
      if (assignment.destination.local() != localDecl.id ||
          assignment.destination.projections().size() != 0 ||
          assignment.initialization != mir::MirInitializationKind::Initialize) {
        return zc::none;
      }
      const uint32_t destinationOrdinal = localDecl.id.ordinal();
      if (assignment.value.kind() == mir::MirRvalueKind::Use) {
        auto lowered = leafOperand(assignment.value.useValue().operand);
        if (lowered == zc::none) { return zc::none; }
        calleeStatements.add(
            Statement::assign(destinationOrdinal, zc::mv(ZC_REQUIRE_NONNULL(lowered))));
      } else if (assignment.value.kind() == mir::MirRvalueKind::Arithmetic) {
        const auto& arithmetic = assignment.value.arithmeticValue();
        auto op = lirArithmeticOpFor(arithmetic, semanticTypes);
        if (op == zc::none || arithmetic.resultType != localDecl.type) { return zc::none; }
        auto left = leafOperand(arithmetic.left);
        auto right = leafOperand(arithmetic.right);
        if (left == zc::none || right == zc::none) { return zc::none; }
        calleeStatements.add(Statement::arithmetic(destinationOrdinal, ZC_REQUIRE_NONNULL(op),
                                                   zc::mv(ZC_REQUIRE_NONNULL(left)),
                                                   zc::mv(ZC_REQUIRE_NONNULL(right))));
      } else if (assignment.value.kind() == mir::MirRvalueKind::Comparison) {
        const auto& comparison = assignment.value.comparisonValue();
        auto op = lirComparisonOpFor(comparison, semanticTypes);
        if (comparison.resultType != localDecl.type) { return zc::none; }
        auto left = leafOperand(comparison.left);
        auto right = leafOperand(comparison.right);
        if (left == zc::none || right == zc::none) { return zc::none; }
        calleeStatements.add(Statement::compare(destinationOrdinal, op,
                                                zc::mv(ZC_REQUIRE_NONNULL(left)),
                                                zc::mv(ZC_REQUIRE_NONNULL(right))));
      } else {
        return zc::none;
      }
    }
    const auto& lastLocal = callee.locals[callee.locals.size() - 1];
    if (lastLocal.type != callee.resultType) { return zc::none; }
    calleeReturnOrdinal = lastLocal.id.ordinal();
    ZC_IF_SOME(value, calleeReturnValue) {
      if (value.kind() == mir::MirOperandKind::Constant || value.place().local() != lastLocal.id ||
          value.place().projections().size() != 0) {
        return zc::none;
      }
    }
  }
  auto calleeEntryId = LirBlockId::fromOrdinal(1);
  if (calleeEntryId == zc::none) { return zc::none; }
  zc::Vector<BasicBlock> calleeBlocks;
  calleeBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(calleeEntryId), zc::mv(calleeStatements),
                              Terminator::returnLocal(calleeReturnOrdinal)));
  zc::Vector<Local> parameters;
  for (size_t index = 0; index < parameterCount; ++index) {
    parameters.add(Local(callee.locals[index].id.ordinal(), parameterCarriers[index]));
  }
  zc::Vector<Local> locals;
  for (size_t index = parameterCount; index < callee.locals.size(); ++index) {
    locals.add(Local(callee.locals[index].id.ordinal(), resultCarrier));
  }
  return Function(callee.owner, zc::heapString("zom.callee"), resultCarrier, zc::mv(parameters),
                  zc::mv(locals), zc::mv(calleeBlocks));
}
}  // namespace

zc::Maybe<Module> MirToLirLowering::lowerScalarLocalCallModule(
    const mir::MirFunction& caller, const mir::MirFunction& callee,
    const type::SemanticTypeStore& semanticTypes) {
  // ---- Caller: one or two scalar UserLocals (RFC 0058 B1/B2 captured
  // environment values) initialized from constants plus one result Temporary;
  // the locals are copied in order as the call arguments.
  if (caller.kind != mir::MirFunctionKind::Function || caller.sourceScopes.size() != 1 ||
      caller.blocks.size() != 2 || caller.resultType != callee.resultType ||
      caller.locals.size() < 2 || caller.locals.size() > 3) {
    return zc::none;
  }
  const size_t argumentCount = caller.locals.size() - 1;
  for (size_t index = 0; index < argumentCount; ++index) {
    if (caller.locals[index].kind != mir::MirLocalKind::UserLocal ||
        caller.locals[index].id.ordinal() != index + 1) {
      return zc::none;
    }
  }
  const auto& resultLocal = caller.locals[argumentCount];
  if (resultLocal.kind != mir::MirLocalKind::Temporary ||
      resultLocal.id.ordinal() != argumentCount + 1 || resultLocal.type != caller.resultType) {
    return zc::none;
  }
  auto callerCarrier = integerCarrierFor(caller.resultType, semanticTypes);
  if (callerCarrier == zc::none) {
    callerCarrier = boolCarrierFor(caller.resultType, semanticTypes);
  }
  if (callerCarrier == zc::none) { return zc::none; }
  const auto callerCarrierValue = ZC_REQUIRE_NONNULL(callerCarrier);
  if (callerCarrierValue.kind() != ValueTypeKind::Integer) { return zc::none; }
  for (size_t index = 0; index < argumentCount; ++index) {
    auto scalarCarrier = integerCarrierFor(caller.locals[index].type, semanticTypes);
    if (scalarCarrier == zc::none) {
      scalarCarrier = boolCarrierFor(caller.locals[index].type, semanticTypes);
    }
    if (scalarCarrier != callerCarrier) { return zc::none; }
  }
  const auto& entry = caller.blocks[0];
  const auto* continuation = mir::findCallContinuation(caller, entry);
  if (continuation == nullptr) { return zc::none; }
  if (entry.statements.size() != 2 * argumentCount + 1 || continuation->statements.size() != 0 ||
      continuation->terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  zc::Vector<Operand> loweredConstants;
  for (size_t index = 0; index < argumentCount; ++index) {
    const auto& liveStatement = entry.statements[2 * index];
    const auto& assignStatement = entry.statements[2 * index + 1];
    if (liveStatement.kind() != mir::MirStatementKind::StorageLive ||
        liveStatement.storageLocal() != caller.locals[index].id ||
        assignStatement.kind() != mir::MirStatementKind::Assign) {
      return zc::none;
    }
    const auto& initialization = assignStatement.assignmentValue();
    if (initialization.initialization != mir::MirInitializationKind::Initialize ||
        initialization.destination.local() != caller.locals[index].id ||
        initialization.destination.projections().size() != 0 ||
        initialization.value.kind() != mir::MirRvalueKind::Use) {
      return zc::none;
    }
    const auto& initializerOperand = initialization.value.useValue().operand;
    if (initializerOperand.kind() != mir::MirOperandKind::Constant ||
        initializerOperand.constantValue().type != caller.locals[index].type) {
      return zc::none;
    }
    auto loweredConstant = lirOperandFor(initializerOperand, callerCarrierValue);
    if (loweredConstant == zc::none) { return zc::none; }
    loweredConstants.add(zc::mv(ZC_REQUIRE_NONNULL(loweredConstant)));
  }
  if (entry.statements[2 * argumentCount].kind() != mir::MirStatementKind::StorageLive ||
      entry.statements[2 * argumentCount].storageLocal() != resultLocal.id ||
      entry.terminator.kind() != mir::MirTerminatorKind::Call) {
    return zc::none;
  }
  const auto& call = entry.terminator.callValue();
  if (call.arguments.size() != argumentCount || call.destination.local() != resultLocal.id ||
      call.destination.projections().size() != 0 || call.normalTarget != continuation->id ||
      call.unwindTarget != zc::none || !call.callee.isSourceFor(callee.owner)) {
    return zc::none;
  }
  for (size_t index = 0; index < argumentCount; ++index) {
    const auto& callArgument = call.arguments[index];
    if (callArgument.kind() == mir::MirOperandKind::Constant ||
        callArgument.place().local() != caller.locals[index].id ||
        callArgument.place().projections().size() != 0 ||
        callArgument.place().rootType() != caller.locals[index].type ||
        callArgument.place().resultType() != caller.locals[index].type) {
      return zc::none;
    }
  }
  const auto& continuationReturn = continuation->terminator.returnValue().value;
  if (continuationReturn == zc::none) { return zc::none; }
  ZC_IF_SOME(value, continuationReturn) {
    if (value.kind() == mir::MirOperandKind::Constant || value.place().local() != resultLocal.id ||
        value.place().projections().size() != 0) {
      return zc::none;
    }
  }

  // ---- Callee: one scalar-body function with one leading parameter local per
  // caller argument; its single block either returns one parameter directly
  // (the identity capture) or computes an admitted use/arithmetic body over
  // them (the two-capture arithmetic closure).
  size_t calleeParameterCount = 0;
  while (calleeParameterCount < callee.locals.size() &&
         callee.locals[calleeParameterCount].kind == mir::MirLocalKind::Parameter) {
    ++calleeParameterCount;
  }
  if (calleeParameterCount != argumentCount) { return zc::none; }
  zc::Vector<ValueType> calleeParameterCarriers;
  for (size_t index = 0; index < calleeParameterCount; ++index) {
    auto parameterCarrier = integerCarrierFor(callee.locals[index].type, semanticTypes);
    if (parameterCarrier == zc::none) {
      parameterCarrier = boolCarrierFor(callee.locals[index].type, semanticTypes);
    }
    if (parameterCarrier == zc::none ||
        ZC_REQUIRE_NONNULL(parameterCarrier) != callerCarrierValue) {
      return zc::none;
    }
    calleeParameterCarriers.add(ZC_REQUIRE_NONNULL(parameterCarrier));
  }
  zc::ArrayPtr<const ValueType> calleeParameterCarrierPtr(calleeParameterCarriers.asPtr());
  auto calleeFunction = lowerScalarBodyCalleeFunction(
      callee, calleeParameterCount, callerCarrierValue, calleeParameterCarrierPtr, semanticTypes);
  if (calleeFunction == zc::none) { return zc::none; }

  auto callerEntryId = LirBlockId::fromOrdinal(1);
  auto callerContId = LirBlockId::fromOrdinal(2);
  if (callerEntryId == zc::none || callerContId == zc::none) { return zc::none; }

  zc::Vector<Function> functions;
  // Function 0: the runnable entry. Each scalar local keeps its constant holder
  // slot; the call passes those slots in order and stores into the result slot.
  {
    zc::Vector<BasicBlock> callerBlocks;
    zc::Vector<Statement> entryStatements;
    zc::Vector<Operand> argumentOperands;
    for (size_t index = 0; index < argumentCount; ++index) {
      entryStatements.add(
          Statement::assign(caller.locals[index].id.ordinal(), zc::mv(loweredConstants[index])));
      argumentOperands.add(Operand::localUse(caller.locals[index].id.ordinal()));
    }
    auto callTerminator = Terminator::callFunction(
        /*calleeIndex=*/1, resultLocal.id.ordinal(), zc::mv(argumentOperands),
        ZC_REQUIRE_NONNULL(callerContId));
    if (callTerminator == zc::none) { return zc::none; }
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerEntryId), zc::mv(entryStatements),
                                ZC_REQUIRE_NONNULL(zc::mv(callTerminator))));
    zc::Vector<Statement> continuationStatements;
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerContId), zc::mv(continuationStatements),
                                Terminator::returnLocal(resultLocal.id.ordinal())));
    zc::Vector<Local> noParameters;
    zc::Vector<Local> locals;
    for (const auto& callerLocal : caller.locals) {
      locals.add(Local(callerLocal.id.ordinal(), callerCarrierValue));
    }
    functions.add(Function(caller.owner, zc::heapString("zom.module_init"), callerCarrierValue,
                           zc::mv(noParameters), zc::mv(locals), zc::mv(callerBlocks)));
  }
  // Function 1: the scalar-body callee (identity or use/arithmetic body).
  functions.add(zc::mv(ZC_REQUIRE_NONNULL(calleeFunction)));

  return Module(zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerCallThenLocalArithmeticModule(
    const mir::MirFunction& caller, const mir::MirFunction& callee,
    const type::SemanticTypeStore& semanticTypes) {
  // ---- Callee: the scalar constant-return shape (no locals, one block
  // returning an integer constant), exactly as the sibling call lowerings admit
  // it.
  if (callee.kind != mir::MirFunctionKind::Function || callee.locals.size() != 0 ||
      callee.blocks.size() != 1 || callee.resultType != caller.resultType) {
    return zc::none;
  }
  auto carrier = integerCarrierFor(callee.resultType, semanticTypes);
  if (carrier == zc::none) { return zc::none; }
  const auto carrierValue = ZC_REQUIRE_NONNULL(carrier);
  if (carrierValue.kind() != ValueTypeKind::Integer) { return zc::none; }
  const auto& calleeBlock = callee.blocks[0];
  if (calleeBlock.statements.size() != 0 ||
      calleeBlock.terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& calleeReturn = calleeBlock.terminator.returnValue().value;
  if (calleeReturn == zc::none) { return zc::none; }
  zc::Maybe<IntegerConstant> calleeConstant;
  ZC_IF_SOME(value, calleeReturn) {
    if (value.kind() != mir::MirOperandKind::Constant ||
        value.constantValue().type != callee.resultType) {
      return zc::none;
    }
    const auto integer = value.constantValue().value.integerValue();
    if (integer == zc::none) { return zc::none; }
    auto bits = zeroExtendedBits(ZC_REQUIRE_NONNULL(integer), carrierValue.integerWidth());
    if (bits == zc::none) { return zc::none; }
    calleeConstant = IntegerConstant::from(carrierValue, ZC_REQUIRE_NONNULL(bits));
  }
  if (calleeConstant == zc::none) { return zc::none; }

  // ---- Caller: one source scope, two or three integer UserLocals at ordinals
  // 1..N, two blocks. No parameter locals: this slice is the parameter-free
  // entry shape that folds to `zom.module_init`. The two-local form has no
  // constant binding, so the call local itself is an arithmetic operand.
  if (caller.kind != mir::MirFunctionKind::Function || caller.sourceScopes.size() != 1 ||
      (caller.locals.size() != 3 && caller.locals.size() != 2) || caller.blocks.size() != 2 ||
      caller.resultType != callee.resultType) {
    return zc::none;
  }
  for (size_t index = 0; index < caller.locals.size(); ++index) {
    const auto& local = caller.locals[index];
    if (local.kind != mir::MirLocalKind::UserLocal || local.id.ordinal() != index + 1 ||
        local.type != caller.resultType) {
      return zc::none;
    }
  }
  const bool hasConstantLocal = caller.locals.size() == 3;
  const auto& callLocal = caller.locals[0];
  // The two-binding form declares no constant local. Bind the call local as a
  // placeholder so the reference stays valid; every read of `constantLocal`
  // below is guarded by `hasConstantLocal`, so the placeholder is never used to
  // describe the shape.
  const auto& constantLocal = hasConstantLocal ? caller.locals[1] : callLocal;
  const auto& resultLocal = caller.locals[hasConstantLocal ? 2 : 1];

  const auto& entry = caller.blocks[0];
  const auto* continuation = mir::findCallContinuation(caller, entry);
  if (continuation == nullptr) { return zc::none; }
  // Entry: StorageLive(call local) then a zero-argument Call into it that
  // continues at the second block.
  if (continuation->id.ordinal() != 2 || entry.statements.size() != 1 ||
      entry.statements[0].kind() != mir::MirStatementKind::StorageLive ||
      entry.statements[0].storageLocal() != callLocal.id ||
      entry.terminator.kind() != mir::MirTerminatorKind::Call) {
    return zc::none;
  }
  const auto& call = entry.terminator.callValue();
  if (call.arguments.size() != 0 || call.destination.local() != callLocal.id ||
      call.destination.projections().size() != 0 || call.normalTarget != continuation->id ||
      call.unwindTarget != zc::none || !call.callee.isSourceFor(callee.owner)) {
    return zc::none;
  }

  // Continuation. Three-binding form:
  //   StorageLive(constant), Assign(constant = <const>),
  //   StorageLive(result), Assign(result = Arithmetic), Return(result).
  // Two-binding form drops the two constant statements:
  //   StorageLive(result), Assign(result = Arithmetic), Return(result).
  const size_t expectedContinuationStatements = hasConstantLocal ? 4 : 2;
  if (continuation->statements.size() != expectedContinuationStatements ||
      continuation->terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const size_t liveResultIndex = hasConstantLocal ? 2 : 0;
  const size_t assignResultIndex = hasConstantLocal ? 3 : 1;
  const auto& liveResult = continuation->statements[liveResultIndex];
  const auto& assignResult = continuation->statements[assignResultIndex];
  if (liveResult.kind() != mir::MirStatementKind::StorageLive ||
      liveResult.storageLocal() != resultLocal.id ||
      assignResult.kind() != mir::MirStatementKind::Assign) {
    return zc::none;
  }
  zc::Maybe<Operand> loweredConstant;
  if (hasConstantLocal) {
    const auto& liveConstant = continuation->statements[0];
    const auto& assignConstant = continuation->statements[1];
    if (liveConstant.kind() != mir::MirStatementKind::StorageLive ||
        liveConstant.storageLocal() != constantLocal.id ||
        assignConstant.kind() != mir::MirStatementKind::Assign) {
      return zc::none;
    }
    const auto& constantAssignment = assignConstant.assignmentValue();
    if (constantAssignment.initialization != mir::MirInitializationKind::Initialize ||
        constantAssignment.destination.local() != constantLocal.id ||
        constantAssignment.destination.projections().size() != 0 ||
        constantAssignment.value.kind() != mir::MirRvalueKind::Use) {
      return zc::none;
    }
    const auto& constantOperand = constantAssignment.value.useValue().operand;
    if (constantOperand.kind() != mir::MirOperandKind::Constant ||
        constantOperand.constantValue().type != constantLocal.type) {
      return zc::none;
    }
    loweredConstant = lirOperandFor(constantOperand, carrierValue);
    if (loweredConstant == zc::none) { return zc::none; }
  }

  // The arithmetic operands are an integer constant or a bare place-use of a
  // local declared before the computing binding, in either order. The MIR
  // strategy admits the same operand set, so no MIR-admitted shape is rejected
  // here. The two-local form has no constant local, so only the call local
  // qualifies as a place operand.
  auto arithmeticLeaf = [&](const mir::MirOperand& operand) -> zc::Maybe<Operand> {
    if (operand.kind() == mir::MirOperandKind::Constant) {
      if (operand.constantValue().type != caller.resultType) { return zc::none; }
      return lirOperandFor(operand, carrierValue);
    }
    if (operand.place().projections().size() != 0) { return zc::none; }
    if (operand.place().local() != callLocal.id &&
        (!hasConstantLocal || operand.place().local() != constantLocal.id)) {
      return zc::none;
    }
    return Operand::localUse(operand.place().local().ordinal());
  };
  const auto& arithmeticAssignment = assignResult.assignmentValue();
  if (arithmeticAssignment.initialization != mir::MirInitializationKind::Initialize ||
      arithmeticAssignment.destination.local() != resultLocal.id ||
      arithmeticAssignment.destination.projections().size() != 0 ||
      arithmeticAssignment.value.kind() != mir::MirRvalueKind::Arithmetic) {
    return zc::none;
  }
  const auto& arithmetic = arithmeticAssignment.value.arithmeticValue();
  if (arithmetic.resultType != caller.resultType) { return zc::none; }
  auto arithmeticOp = lirArithmeticOpFor(arithmetic, semanticTypes);
  if (arithmeticOp == zc::none) { return zc::none; }
  auto left = arithmeticLeaf(arithmetic.left);
  auto right = arithmeticLeaf(arithmetic.right);
  if (left == zc::none || right == zc::none) { return zc::none; }
  const auto& continuationReturn = continuation->terminator.returnValue().value;
  if (continuationReturn == zc::none) { return zc::none; }
  ZC_IF_SOME(value, continuationReturn) {
    if (value.kind() == mir::MirOperandKind::Constant || value.place().local() != resultLocal.id ||
        value.place().projections().size() != 0) {
      return zc::none;
    }
  }

  auto callerEntryId = LirBlockId::fromOrdinal(1);
  auto callerContinuationId = LirBlockId::fromOrdinal(2);
  auto calleeEntryId = LirBlockId::fromOrdinal(1);
  if (callerEntryId == zc::none || callerContinuationId == zc::none || calleeEntryId == zc::none) {
    return zc::none;
  }

  zc::Vector<Function> functions;
  // Function 0: the caller. Its Call terminator targets function index 1 (the
  // callee), stores the integer result into the call local, and continues to
  // the second block that evaluates the constant and the arithmetic.
  {
    zc::Vector<BasicBlock> callerBlocks;
    zc::Vector<Statement> entryStatements;
    zc::Vector<Operand> noArguments;
    auto callTerminator =
        Terminator::callFunction(/*calleeIndex=*/1, callLocal.id.ordinal(), zc::mv(noArguments),
                                 ZC_REQUIRE_NONNULL(callerContinuationId));
    if (callTerminator == zc::none) { return zc::none; }
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerEntryId), zc::mv(entryStatements),
                                zc::mv(ZC_REQUIRE_NONNULL(callTerminator))));
    zc::Vector<Statement> continuationStatements;
    if (hasConstantLocal) {
      continuationStatements.add(Statement::assign(constantLocal.id.ordinal(),
                                                   zc::mv(ZC_REQUIRE_NONNULL(loweredConstant))));
    }
    continuationStatements.add(
        Statement::arithmetic(resultLocal.id.ordinal(), ZC_REQUIRE_NONNULL(arithmeticOp),
                              zc::mv(ZC_REQUIRE_NONNULL(left)), zc::mv(ZC_REQUIRE_NONNULL(right))));
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerContinuationId),
                                zc::mv(continuationStatements),
                                Terminator::returnLocal(resultLocal.id.ordinal())));
    zc::Vector<Local> locals;
    locals.add(Local(callLocal.id.ordinal(), carrierValue));
    if (hasConstantLocal) { locals.add(Local(constantLocal.id.ordinal(), carrierValue)); }
    locals.add(Local(resultLocal.id.ordinal(), carrierValue));
    zc::Vector<Local> parameters;
    functions.add(Function(caller.owner, moduleEntrySymbol(0), carrierValue, zc::mv(parameters),
                           zc::mv(locals), zc::mv(callerBlocks)));
  }

  // Function 1: the callee, a single block returning the integer constant.
  {
    zc::Vector<BasicBlock> calleeBlocks;
    calleeBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(calleeEntryId),
                                Terminator::returnInteger(ZC_REQUIRE_NONNULL(calleeConstant))));
    functions.add(
        Function(callee.owner, zc::heapString("zom.callee"), carrierValue, zc::mv(calleeBlocks)));
  }

  return Module(zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerCallModuleWithArguments(
    const mir::MirFunction& caller, const mir::MirFunction& callee,
    const type::SemanticTypeStore& semanticTypes) {
  // Callee: exactly two parameter locals, one block returning the first
  // parameter. Each parameter rides its own integer carrier; the return is a
  // place-use of parameter 0.
  if (callee.kind != mir::MirFunctionKind::Function || callee.locals.size() != 2 ||
      callee.blocks.size() != 1) {
    return zc::none;
  }
  const auto& calleeParam0 = callee.locals[0];
  const auto& calleeParam1 = callee.locals[1];
  if (calleeParam0.kind != mir::MirLocalKind::Parameter ||
      calleeParam1.kind != mir::MirLocalKind::Parameter || calleeParam0.type != callee.resultType) {
    return zc::none;
  }
  auto calleeCarrier = integerCarrierFor(callee.resultType, semanticTypes);
  auto calleeParam1Carrier = integerCarrierFor(calleeParam1.type, semanticTypes);
  if (calleeCarrier == zc::none || calleeParam1Carrier == zc::none) { return zc::none; }
  const auto calleeCarrierValue = ZC_REQUIRE_NONNULL(calleeCarrier);
  const uint32_t calleeParam0Ordinal = calleeParam0.id.ordinal();
  const uint32_t calleeParam1Ordinal = calleeParam1.id.ordinal();
  const auto& calleeBlock = callee.blocks[0];
  if (calleeBlock.statements.size() != 0 ||
      calleeBlock.terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& calleeReturn = calleeBlock.terminator.returnValue().value;
  if (calleeReturn == zc::none) { return zc::none; }
  bool calleeReturnsParam0 = false;
  ZC_IF_SOME(value, calleeReturn) {
    calleeReturnsParam0 = value.kind() != mir::MirOperandKind::Constant &&
                          value.place().local() == calleeParam0.id &&
                          value.place().projections().size() == 0;
  }
  if (!calleeReturnsParam0) { return zc::none; }

  // Caller: reuse the shared scalar-call caller builder. It admits both the
  // trailing-one-local initializer shape and the trailing-two-local
  // Temporary/FunctionResult return shape, with the two arguments as integer
  // constants or leading-parameter uses and the call targeting the callee.
  size_t callerParameterCount = 0;
  while (callerParameterCount < caller.locals.size() &&
         caller.locals[callerParameterCount].kind == mir::MirLocalKind::Parameter) {
    ++callerParameterCount;
  }
  auto callerFunction = buildMonoCallerFunction(
      caller, callee, mir::MirCallableIdentity::source(callee.owner), calleeCarrierValue,
      semanticTypes, /*calleeIndex=*/1, moduleEntrySymbol(callerParameterCount));
  if (callerFunction == zc::none) { return zc::none; }

  auto calleeEntryId = LirBlockId::fromOrdinal(1);
  if (calleeEntryId == zc::none) { return zc::none; }

  zc::Vector<Function> functions;
  functions.add(zc::mv(ZC_ASSERT_NONNULL(callerFunction)));

  // Function 1: the callee, two parameters, a single block returning parameter 0.
  {
    zc::Vector<BasicBlock> calleeBlocks;
    zc::Vector<Statement> none;
    calleeBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(calleeEntryId), zc::mv(none),
                                Terminator::returnLocal(calleeParam0Ordinal)));
    zc::Vector<Local> parameters;
    parameters.add(Local(calleeParam0Ordinal, calleeCarrierValue));
    parameters.add(Local(calleeParam1Ordinal, ZC_REQUIRE_NONNULL(calleeParam1Carrier)));
    zc::Vector<Local> locals;
    functions.add(Function(callee.owner, zc::heapString("zom.callee"), calleeCarrierValue,
                           zc::mv(parameters), zc::mv(locals), zc::mv(calleeBlocks)));
  }

  return Module(zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerCodePointerCallModule(
    const mir::MirFunction& caller, const mir::MirFunction& callee,
    const type::SemanticTypeStore& semanticTypes) {
  // RFC 0057 slice 1b/2: a non-capturing or Copy-captured closure called through
  // its stored function-address value. The callee has P leading parameter
  // locals (P in 1..kMaxCallArguments) and one block that either returns one
  // parameter directly (the identity/one-capture body) or computes an admitted
  // Use/Arithmetic/Comparison value over them (the two-capture arithmetic
  // body). The caller materializes the callee's address into one pointer local,
  // optionally copies it through a bounded chain, calls through the final slot
  // with P scalar constant or captured-local arguments, stores the scalar
  // result, and returns it. The callee lowers to function ordinal 2; the caller
  // folds to the parameter-free zom.module_init entry.
  // P in 0..kMaxCallArguments and one block that either returns one scalar
  // constant directly (P == 0, no locals) or returns a parameter / an admitted
  // Use/Arithmetic/Comparison value over P leading parameter locals (P >= 1).
  if (callee.kind != mir::MirFunctionKind::Function || callee.blocks.size() != 1) {
    return zc::none;
  }
  size_t parameterCount = 0;
  while (parameterCount < callee.locals.size() &&
         callee.locals[parameterCount].kind == mir::MirLocalKind::Parameter) {
    ++parameterCount;
  }
  if (parameterCount > lir::kMaxCallArguments) { return zc::none; }
  zc::Vector<ValueType> parameterCarriers;
  for (size_t p = 0; p < parameterCount; ++p) {
    auto carrier = scalarCarrierFor(callee.locals[p].type, semanticTypes);
    if (carrier == zc::none) { return zc::none; }
    parameterCarriers.add(ZC_REQUIRE_NONNULL(carrier));
  }
  auto resultCarrier = integerCarrierFor(callee.resultType, semanticTypes);
  if (resultCarrier == zc::none) {
    resultCarrier = boolCarrierFor(callee.resultType, semanticTypes);
  }
  if (resultCarrier == zc::none) { return zc::none; }
  const ValueType resultCarrierValue = ZC_REQUIRE_NONNULL(resultCarrier);
  zc::ArrayPtr<const ValueType> parameterCarrierPtr(parameterCarriers.asPtr());

  zc::Maybe<Function> calleeFunction;
  if (parameterCount == 0) {
    // Zero-argument code-pointer callee: a parameterless, local-less single
    // block that returns one scalar constant. The caller invokes it through
    // the function pointer with an empty argument vector.
    const auto& constantBlock = callee.blocks[0];
    if (callee.locals.size() != 0 || constantBlock.statements.size() != 0 ||
        constantBlock.terminator.kind() != mir::MirTerminatorKind::Return) {
      return zc::none;
    }
    const auto& constantReturnMaybe = constantBlock.terminator.returnValue().value;
    if (constantReturnMaybe == zc::none ||
        ZC_ASSERT_NONNULL(constantReturnMaybe).kind() != mir::MirOperandKind::Constant ||
        ZC_ASSERT_NONNULL(constantReturnMaybe).constantValue().type != callee.resultType) {
      return zc::none;
    }
    const auto& constantReturn = ZC_ASSERT_NONNULL(constantReturnMaybe);
    auto constantCalleeEntryId = LirBlockId::fromOrdinal(1);
    if (constantCalleeEntryId == zc::none) { return zc::none; }
    zc::Vector<BasicBlock> constantCalleeBlocks;
    const auto floatValue = constantReturn.constantValue().value.floatValue();
    if (floatValue != zc::none) {
      if (resultCarrierValue.kind() != ValueTypeKind::Float) { return zc::none; }
      auto floatConstant = floatConstantFrom(ZC_REQUIRE_NONNULL(floatValue), resultCarrierValue);
      if (floatConstant == zc::none) { return zc::none; }
      constantCalleeBlocks.add(
          BasicBlock(ZC_REQUIRE_NONNULL(constantCalleeEntryId),
                     Terminator::returnFloat(ZC_REQUIRE_NONNULL(floatConstant))));
    } else {
      const auto integer = constantReturn.constantValue().value.integerValue();
      if (integer == zc::none || resultCarrierValue.kind() != ValueTypeKind::Integer) {
        return zc::none;
      }
      auto bits = zeroExtendedBits(ZC_REQUIRE_NONNULL(integer), resultCarrierValue.integerWidth());
      if (bits == zc::none) { return zc::none; }
      auto integerConstant = IntegerConstant::from(resultCarrierValue, ZC_REQUIRE_NONNULL(bits));
      if (integerConstant == zc::none) { return zc::none; }
      constantCalleeBlocks.add(
          BasicBlock(ZC_REQUIRE_NONNULL(constantCalleeEntryId),
                     Terminator::returnInteger(ZC_REQUIRE_NONNULL(integerConstant))));
    }
    calleeFunction = Function(callee.owner, zc::heapString("zom.callee"), resultCarrierValue,
                              zc::mv(constantCalleeBlocks));
  } else {
    if (callee.locals.size() < 1) { return zc::none; }
    calleeFunction = lowerScalarBodyCalleeFunction(callee, parameterCount, resultCarrierValue,
                                                   parameterCarrierPtr, semanticTypes);
    if (calleeFunction == zc::none) { return zc::none; }
  }

  // Caller: zero parameters, two blocks (entry address/copies + indirect call,
  // continuation return). The pointer operand may be the FunctionAddress local
  // itself or the end of a bounded chain of whole-local copies starting there
  // (`let f = fn ...; let g = f; ... g(42)`). The trailing local is the scalar
  // call result.
  if (caller.kind != mir::MirFunctionKind::Function || caller.locals.size() < 2 ||
      caller.blocks.size() != 2 || caller.resultType != callee.resultType) {
    return zc::none;
  }
  size_t callerParameterCount = 0;
  while (callerParameterCount < caller.locals.size() &&
         caller.locals[callerParameterCount].kind == mir::MirLocalKind::Parameter) {
    ++callerParameterCount;
  }
  if (callerParameterCount != 0) { return zc::none; }

  const auto& entry = caller.blocks[0];
  const auto* continuation = mir::findCallContinuation(caller, entry);
  if (continuation == nullptr) { return zc::none; }
  if (entry.terminator.kind() != mir::MirTerminatorKind::CodePointerCall) { return zc::none; }
  const auto& pointerCall = entry.terminator.codePointerCallValue();
  if (pointerCall.function.kind() == mir::MirOperandKind::Constant ||
      pointerCall.function.place().projections().size() != 0 ||
      pointerCall.arguments.size() != parameterCount ||
      pointerCall.effect.kind() != mir::MirCallEffectKind::NoActivation ||
      pointerCall.destination.projections().size() != 0 ||
      pointerCall.normalTarget != continuation->id || pointerCall.unwindTarget != zc::none) {
    return zc::none;
  }
  const auto pointerId = pointerCall.function.place().local();
  const auto resultId = pointerCall.destination.local();
  if (!pointerId.isValid() || !resultId.isValid() || pointerId == resultId) { return zc::none; }

  auto localIndex = [&](mir::MirLocalId id) -> zc::Maybe<size_t> {
    for (size_t index = 0; index < caller.locals.size(); ++index) {
      if (caller.locals[index].id == id) { return index; }
    }
    return zc::none;
  };
  const auto resultIndex = localIndex(resultId);
  if (resultIndex == zc::none) { return zc::none; }
  const auto& resultLocal = caller.locals[ZC_ASSERT_NONNULL(resultIndex)];
  if (resultLocal.type != caller.resultType) { return zc::none; }
  const uint32_t pointerOrdinal = pointerId.ordinal();
  const uint32_t resultOrdinal = resultId.ordinal();

  // Resolve the pointer copy chain from the entry-block Initialize assigns.
  // Each chain local is initialized exactly once, either from FunctionAddress
  // (the origin) or from a whole-local copy of the previous chain local.
  zc::Vector<mir::MirLocalId> reverseChain;
  zc::Maybe<mir::MirLocalId> originId;
  {
    mir::MirLocalId current = pointerId;
    for (uint32_t steps = 0; steps <= caller.locals.size(); ++steps) {
      const mir::MirRvalue* initializer = nullptr;
      for (const auto& statement : entry.statements) {
        if (statement.kind() != mir::MirStatementKind::Assign) { continue; }
        const auto& assignment = statement.assignmentValue();
        if (assignment.destination.projections().size() != 0 ||
            assignment.destination.local() != current) {
          continue;
        }
        if (initializer != nullptr) { return zc::none; }
        if (assignment.initialization != mir::MirInitializationKind::Initialize) {
          return zc::none;
        }
        initializer = &assignment.value;
      }
      if (initializer == nullptr) { return zc::none; }
      if (initializer->kind() == mir::MirRvalueKind::FunctionAddress) {
        if (initializer->functionAddressValue().function != callee.owner) { return zc::none; }
        originId = current;
        break;
      }
      if (initializer->kind() != mir::MirRvalueKind::Use) { return zc::none; }
      const auto& operand = initializer->useValue().operand;
      if (operand.kind() == mir::MirOperandKind::Constant ||
          operand.place().projections().size() != 0) {
        return zc::none;
      }
      const auto previous = operand.place().local();
      for (const auto& link : reverseChain) {
        if (link == current) { return zc::none; }
      }
      // Record the current alias local (not the predecessor): the vector walks
      // from the call-site pointer back to the origin, so reconstruction reads
      // it in reverse to obtain origin-first order.
      reverseChain.add(current);
      current = previous;
    }
    if (originId == zc::none) { return zc::none; }
  }

  // Every entry statement must be a StorageLive/StorageDead of a captured,
  // chain, or result local, an Initialize assign of one captured local from a
  // matching constant, or one of the chain Initialize assigns in source order.
  zc::Vector<mir::MirLocalId> chainOrder;
  chainOrder.add(ZC_ASSERT_NONNULL(originId));
  for (size_t index = reverseChain.size(); index > 0; --index) {
    chainOrder.add(reverseChain[index - 1]);
  }
  // Leading captured locals: every dense local ordinal before the origin that
  // is a UserLocal, each initialized from a constant exactly once.
  struct CapturedLocal {
    mir::MirLocalId id;
    Operand constant;
  };
  zc::Vector<CapturedLocal> capturedLocals;
  {
    size_t localIndexCursor = 0;
    while (caller.locals[localIndexCursor].id.ordinal() != ZC_ASSERT_NONNULL(originId).ordinal()) {
      const auto& local = caller.locals[localIndexCursor];
      if (local.kind != mir::MirLocalKind::UserLocal ||
          local.id.ordinal() != localIndexCursor + 1) {
        return zc::none;
      }
      auto carrier = scalarCarrierFor(local.type, semanticTypes);
      if (carrier == zc::none) { return zc::none; }
      const mir::MirRvalue* initializer = nullptr;
      for (const auto& statement : entry.statements) {
        if (statement.kind() != mir::MirStatementKind::Assign) { continue; }
        const auto& assignment = statement.assignmentValue();
        if (assignment.destination.local() != local.id) { continue; }
        if (initializer != nullptr) { return zc::none; }
        initializer = &assignment.value;
      }
      if (initializer == nullptr || initializer->kind() != mir::MirRvalueKind::Use ||
          initializer->useValue().operand.kind() != mir::MirOperandKind::Constant ||
          initializer->useValue().operand.constantValue().type != local.type) {
        return zc::none;
      }
      auto lowered = lirOperandFor(initializer->useValue().operand, ZC_REQUIRE_NONNULL(carrier));
      if (lowered == zc::none) { return zc::none; }
      capturedLocals.add(CapturedLocal{local.id, zc::mv(ZC_ASSERT_NONNULL(lowered))});
      ++localIndexCursor;
    }
  }
  const size_t capturedCount = capturedLocals.size();
  if (capturedCount > 2) { return zc::none; }
  auto namesCapturedChainOrResult = [&](mir::MirLocalId id) -> bool {
    if (id == resultId) { return true; }
    for (const auto& captured : capturedLocals) {
      if (captured.id == id) { return true; }
    }
    for (const auto& link : chainOrder) {
      if (link == id) { return true; }
    }
    return false;
  };
  size_t capturedAssignPosition = 0;
  size_t chainAssignPosition = 0;
  for (const auto& statement : entry.statements) {
    if (statement.kind() == mir::MirStatementKind::StorageLive ||
        statement.kind() == mir::MirStatementKind::StorageDead) {
      if (!namesCapturedChainOrResult(statement.storageLocal())) { return zc::none; }
      continue;
    }
    if (statement.kind() != mir::MirStatementKind::Assign) { return zc::none; }
    const auto& assignment = statement.assignmentValue();
    if (assignment.destination.projections().size() != 0) { return zc::none; }
    if (capturedAssignPosition < capturedCount &&
        assignment.destination.local() == capturedLocals[capturedAssignPosition].id) {
      ++capturedAssignPosition;
      continue;
    }
    if (chainAssignPosition < chainOrder.size() &&
        assignment.destination.local() == chainOrder[chainAssignPosition]) {
      ++chainAssignPosition;
      continue;
    }
    return zc::none;
  }
  if (capturedAssignPosition != capturedCount || chainAssignPosition != chainOrder.size()) {
    return zc::none;
  }

  // The declared local set must be exactly the captured locals, the chain
  // locals, and the result local; their ordinals are dense starting at one.
  if (caller.locals.size() != capturedCount + chainOrder.size() + 1) { return zc::none; }
  for (size_t index = 0; index < caller.locals.size(); ++index) {
    if (caller.locals[index].id.ordinal() != index + 1) { return zc::none; }
  }
  // Local-use call arguments name the captured locals; constant arguments are
  // the declared parameter arguments. The captured-only form passes local
  // arguments exclusively; the mixed slice-2 form is exactly one leading
  // constant followed by one local-use argument.
  size_t constantArgumentCount = 0;
  for (size_t index = 0; index < pointerCall.arguments.size(); ++index) {
    const auto& argument = pointerCall.arguments[index];
    if (argument.kind() == mir::MirOperandKind::Constant) {
      ++constantArgumentCount;
      continue;
    }
    if (argument.kind() != mir::MirOperandKind::Copy &&
        argument.kind() != mir::MirOperandKind::Move) {
      return zc::none;
    }
  }
  const size_t localArgumentCount = pointerCall.arguments.size() - constantArgumentCount;
  // Mixed only when both a declared constant and a captured local are present;
  // a constants-only non-capturing value call keeps its original edge.
  const bool mixedArguments = constantArgumentCount != 0 && localArgumentCount != 0;
  if (localArgumentCount != capturedCount) { return zc::none; }
  if (constantArgumentCount > kMaxCallArguments) { return zc::none; }
  if (mixedArguments && (pointerCall.arguments.size() != 2 || constantArgumentCount != 1)) {
    return zc::none;
  }

  zc::Vector<Operand> argumentOperands;
  for (size_t index = 0; index < parameterCount; ++index) {
    const auto& argument = pointerCall.arguments[index];
    if (argument.kind() == mir::MirOperandKind::Constant) {
      if (argument.constantValue().type != callee.locals[index].type) { return zc::none; }
    } else {
      if (argument.place().projections().size() != 0 ||
          argument.place().rootType() != callee.locals[index].type) {
        return zc::none;
      }
      // The single local-use argument of the mixed form names the one captured
      // local; in the captured-only form argument i names captured local i.
      const size_t capturedIndex = mixedArguments ? 0 : index;
      if (argument.place().local() != capturedLocals[capturedIndex].id) { return zc::none; }
    }
    auto lowered = lirOperandFor(argument, parameterCarriers[index]);
    if (lowered == zc::none) { return zc::none; }
    argumentOperands.add(zc::mv(ZC_ASSERT_NONNULL(lowered)));
  }

  if (continuation->statements.size() != 0 ||
      continuation->terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& continuationReturn = continuation->terminator.returnValue().value;
  if (continuationReturn == zc::none) { return zc::none; }
  ZC_IF_SOME(value, continuationReturn) {
    if (value.kind() == mir::MirOperandKind::Constant || value.place().projections().size() != 0 ||
        value.place().local() != resultId) {
      return zc::none;
    }
  }

  auto callerEntryId = LirBlockId::fromOrdinal(1);
  auto callerContId = LirBlockId::fromOrdinal(2);
  if (callerEntryId == zc::none || callerContId == zc::none) { return zc::none; }

  zc::Vector<Function> functions;

  // The callee (identity or arithmetic body) was built above so its parameter
  // carriers stay available for the caller's indirect-call terminator; it is
  // appended after the caller to keep the callee at function ordinal 2.

  // Function 0: the caller. Its entry initializes each captured scalar local,
  // materializes the callee address into the chain origin, copies it through
  // each alias local, then calls through the final pointer slot with the
  // constant or captured-local arguments, stores the scalar result, and
  // continues to the return.
  {
    zc::Vector<Statement> entryStatements;
    for (size_t index = 0; index < capturedCount; ++index) {
      entryStatements.add(Statement::assign(capturedLocals[index].id.ordinal(),
                                            zc::mv(capturedLocals[index].constant)));
    }
    // The callee is the second function of this module, hence ordinal 2.
    entryStatements.add(
        Statement::functionSymbolAddr(chainOrder[0].ordinal(), /*functionOrdinal=*/2));
    for (size_t index = 1; index < chainOrder.size(); ++index) {
      entryStatements.add(Statement::assign(chainOrder[index].ordinal(),
                                            Operand::localUse(chainOrder[index - 1].ordinal())));
    }
    auto indirectCall = Terminator::indirectCall(
        pointerOrdinal, resultOrdinal, zc::mv(argumentOperands), resultCarrierValue,
        zc::mv(parameterCarriers), ZC_REQUIRE_NONNULL(callerContId));
    if (indirectCall == zc::none) { return zc::none; }
    zc::Vector<BasicBlock> callerBlocks;
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerEntryId), zc::mv(entryStatements),
                                ZC_ASSERT_NONNULL(zc::mv(indirectCall))));
    zc::Vector<Statement> contStatements;
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerContId), zc::mv(contStatements),
                                Terminator::returnLocal(resultOrdinal)));
    zc::Vector<Local> parameters;
    zc::Vector<Local> locals;
    for (const auto& captured : capturedLocals) {
      auto carrier = scalarCarrierFor(caller.locals[captured.id.ordinal() - 1].type, semanticTypes);
      if (carrier == zc::none) { return zc::none; }
      locals.add(Local(captured.id.ordinal(), ZC_REQUIRE_NONNULL(carrier)));
    }
    for (const auto& link : chainOrder) {
      locals.add(Local(link.ordinal(), ValueType::pointer(0)));
    }
    locals.add(Local(resultOrdinal, resultCarrierValue));
    functions.add(Function(caller.owner, zc::heapString("zom.module_init"), resultCarrierValue,
                           zc::mv(parameters), zc::mv(locals), zc::mv(callerBlocks)));
  }
  functions.add(zc::mv(ZC_REQUIRE_NONNULL(calleeFunction)));

  return Module(zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerTaskSpawnModule(
    const mir::MirFunction& caller, const mir::MirFunction& thunk,
    const type::SemanticTypeStore& semanticTypes) {
  // RFC 0066 G4-4: a two-block task-spawn caller plus its ordinary entry
  // thunk. The MIR carries the thunk as a source identity rather than an
  // operand, so one LIR pointer slot is synthesized (the highest ordinal) and
  // populated by a FunctionSymbolAddr resolving the thunk's function ordinal.
  // The runtime entry then sees [thunk pointer, spawn argument] and returns
  // the i64 TCB handle into the spawn destination.
  if (caller.kind != mir::MirFunctionKind::Function || caller.blocks.size() != 2 ||
      caller.sourceScopes.size() != 1) {
    return zc::none;
  }
  const auto& entryMirBlock = caller.blocks[0];
  const auto& continuationMirBlock = caller.blocks[1];
  if (entryMirBlock.terminator.kind() != mir::MirTerminatorKind::TaskSpawn) { return zc::none; }
  const auto& spawn = entryMirBlock.terminator.taskSpawnValue();
  // The role contract admits any i64 argument, not only a literal: a constant
  // or an unprojected Copy/Move place both lower through lirOperandFor. A
  // projected place stays fail-closed here; a wrong-width slot is rejected by
  // the LIR verifier's ExternCall carrier check.
  const bool argumentIsConstant = spawn.argument.kind() == mir::MirOperandKind::Constant;
  const bool argumentIsUnprojectedPlace = (spawn.argument.kind() == mir::MirOperandKind::Copy ||
                                           spawn.argument.kind() == mir::MirOperandKind::Move) &&
                                          spawn.argument.place().projections().size() == 0;
  if (spawn.entry.kind() != mir::MirCallableIdentityKind::Source ||
      !spawn.entry.isSourceFor(thunk.owner) ||
      !(argumentIsConstant || argumentIsUnprojectedPlace) ||
      spawn.destination.projections().size() != 0) {
    return zc::none;
  }
  auto i64Maybe = ValueType::integer(IntegerBitWidth::Bit64);
  if (i64Maybe == zc::none) { return zc::none; }
  const ValueType i64Carrier = ZC_REQUIRE_NONNULL(i64Maybe);
  const ValueType pointerCarrier = ValueType::pointer(0);

  // Dense one-based MIR locals with a leading parameter run.
  size_t parameterCount = 0;
  while (parameterCount < caller.locals.size() &&
         caller.locals[parameterCount].kind == mir::MirLocalKind::Parameter) {
    ++parameterCount;
  }
  for (size_t i = 0; i < caller.locals.size(); ++i) {
    if (caller.locals[i].id.ordinal() != i + 1) { return zc::none; }
  }
  const uint32_t handleOrdinal = spawn.destination.local().ordinal();
  if (handleOrdinal == 0 || handleOrdinal > caller.locals.size()) { return zc::none; }
  const uint32_t thunkSlotOrdinal = static_cast<uint32_t>(caller.locals.size()) + 1;

  zc::Vector<Local> lirParameters;
  for (size_t i = 0; i < parameterCount; ++i) {
    auto carrier = scalarCarrierFor(caller.locals[i].type, semanticTypes);
    if (carrier == zc::none) { return zc::none; }
    lirParameters.add(Local(caller.locals[i].id.ordinal(), ZC_REQUIRE_NONNULL(carrier)));
  }
  zc::Vector<Local> lirLocals;
  for (size_t i = parameterCount; i < caller.locals.size(); ++i) {
    // The spawn destination is the opaque i64 TCB address no matter its nominal
    // Task<i64> MIR type; every other local keeps its own resolved carrier.
    ValueType carrier = i64Carrier;
    if (caller.locals[i].id != spawn.destination.local()) {
      auto resolved = scalarCarrierFor(caller.locals[i].type, semanticTypes);
      if (resolved == zc::none) { return zc::none; }
      carrier = ZC_REQUIRE_NONNULL(resolved);
    }
    lirLocals.add(Local(caller.locals[i].id.ordinal(), carrier));
  }
  // The synthesized thunk-address slot: one beyond the MIR local range.
  lirLocals.add(Local(thunkSlotOrdinal, pointerCarrier));

  // Block 1: materialize the thunk address, then invoke the runtime entry.
  zc::Vector<Statement> entryStatements;
  // The thunk is the second function of this module.
  entryStatements.add(Statement::functionSymbolAddr(thunkSlotOrdinal, /*functionOrdinal=*/2));
  zc::Vector<Operand> externArguments;
  externArguments.add(Operand::localUse(thunkSlotOrdinal));
  auto argumentOperand = lirOperandFor(spawn.argument, i64Carrier);
  if (argumentOperand == zc::none) { return zc::none; }
  externArguments.add(zc::mv(ZC_REQUIRE_NONNULL(argumentOperand)));
  zc::Vector<ValueType> externParameterCarriers;
  externParameterCarriers.add(pointerCarrier);
  externParameterCarriers.add(i64Carrier);
  auto normalTarget = LirBlockId::fromOrdinal(spawn.normalTarget.ordinal());
  if (normalTarget == zc::none) { return zc::none; }
  auto externCall = Terminator::externCall(
      zc::heapString("__zom_task_spawn"), handleOrdinal, zc::mv(externArguments), i64Carrier,
      zc::mv(externParameterCarriers), ZC_REQUIRE_NONNULL(normalTarget));
  if (externCall == zc::none) { return zc::none; }
  auto entryId = LirBlockId::fromOrdinal(1);
  if (entryId == zc::none) { return zc::none; }
  zc::Vector<BasicBlock> lirBlocks;
  lirBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(entryId), zc::mv(entryStatements),
                           ZC_ASSERT_NONNULL(zc::mv(externCall))));

  // Block 2: the continuation return (a constant folds to ReturnInteger, an
  // unprojected local to ReturnLocal).
  const auto& continuation = continuationMirBlock.terminator;
  if (continuation.kind() != mir::MirTerminatorKind::Return ||
      continuation.returnValue().value == zc::none) {
    return zc::none;
  }
  const auto& returned = ZC_ASSERT_NONNULL(continuation.returnValue().value);
  zc::Maybe<Terminator> continuationTerminator;
  if (returned.kind() == mir::MirOperandKind::Constant) {
    auto carrier = scalarCarrierFor(caller.resultType, semanticTypes);
    if (carrier == zc::none) { return zc::none; }
    auto returnOperand = lirOperandFor(returned, ZC_REQUIRE_NONNULL(carrier));
    if (returnOperand == zc::none || !ZC_REQUIRE_NONNULL(returnOperand).isConstant() ||
        ZC_REQUIRE_NONNULL(returnOperand).isFloatConstant() ||
        ZC_REQUIRE_NONNULL(returnOperand).isAggregateConstant()) {
      return zc::none;
    }
    continuationTerminator =
        Terminator::returnInteger(ZC_REQUIRE_NONNULL(returnOperand).constantValue());
  } else if (returned.kind() == mir::MirOperandKind::Copy ||
             returned.kind() == mir::MirOperandKind::Move) {
    if (returned.place().projections().size() != 0) { return zc::none; }
    continuationTerminator = Terminator::returnLocal(returned.place().local().ordinal());
  } else {
    return zc::none;
  }
  lirBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(normalTarget), zc::Vector<Statement>(),
                           ZC_ASSERT_NONNULL(zc::mv(continuationTerminator))));

  zc::Vector<Function> functions;
  functions.add(Function(caller.owner, zc::heapString("zom.task_spawn_owner"), i64Carrier,
                         zc::mv(lirParameters), zc::mv(lirLocals), zc::mv(lirBlocks)));

  // The thunk lowers independently as the second module function; the
  // FunctionSymbolAddr above resolves its ordinal. It is address-taken only
  // inside this module, so mark it internal: its symbol must not enter the
  // export set or two spawn modules could present duplicate definitions.
  auto thunkModule = lowerGeneralScalarFunction(thunk, semanticTypes);
  if (thunkModule == zc::none) { return zc::none; }
  auto thunkFunctions = ZC_REQUIRE_NONNULL(thunkModule).takeFunctions();
  if (thunkFunctions.size() != 1) { return zc::none; }
  functions.add(zc::mv(thunkFunctions[0]).withLinkage(FunctionLinkage::Internal));

  return Module(zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerCombinedTaskSpawnJoinModule(
    const mir::MirFunction& caller, const mir::MirFunction& thunk,
    const type::SemanticTypeStore& semanticTypes) {
  // RFC 0060 W6: a three-block combined spawn-join caller plus its ordinary
  // entry thunk. As in the standalone spawn lowerer, the thunk identity is not
  // a MIR operand, so one LIR pointer slot beyond the MIR local range is
  // synthesized and populated by a FunctionSymbolAddr resolving the thunk's
  // function ordinal. The spawn block calls the runtime spawn entry, the join
  // block consumes the moved handle through the runtime join entry, and the
  // final block returns the answer slot.
  if (caller.kind != mir::MirFunctionKind::Function || caller.blocks.size() != 3 ||
      caller.sourceScopes.size() != 1) {
    return zc::none;
  }
  const auto& entryMirBlock = caller.blocks[0];
  const auto& joinMirBlock = caller.blocks[1];
  const auto& returnMirBlock = caller.blocks[2];
  if (entryMirBlock.terminator.kind() != mir::MirTerminatorKind::TaskSpawn ||
      joinMirBlock.terminator.kind() != mir::MirTerminatorKind::TaskJoin ||
      returnMirBlock.terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& spawn = entryMirBlock.terminator.taskSpawnValue();
  const auto& join = joinMirBlock.terminator.taskJoinValue();
  const bool argumentIsConstant = spawn.argument.kind() == mir::MirOperandKind::Constant;
  const bool argumentIsUnprojectedPlace = (spawn.argument.kind() == mir::MirOperandKind::Copy ||
                                           spawn.argument.kind() == mir::MirOperandKind::Move) &&
                                          spawn.argument.place().projections().size() == 0;
  if (spawn.entry.kind() != mir::MirCallableIdentityKind::Source ||
      !spawn.entry.isSourceFor(thunk.owner) ||
      !(argumentIsConstant || argumentIsUnprojectedPlace) ||
      spawn.destination.projections().size() != 0) {
    return zc::none;
  }
  // The join is the single Linear consumption of the spawned handle and writes
  // an unprojected answer slot; the two terminators chain through dense block
  // edges and the final return reads the answer slot itself.
  if (join.handle.kind() != mir::MirOperandKind::Move ||
      join.handle.place().projections().size() != 0 || join.destination.projections().size() != 0 ||
      join.handle.place().local() != spawn.destination.local() ||
      spawn.normalTarget != joinMirBlock.id || join.normalTarget != returnMirBlock.id) {
    return zc::none;
  }
  const auto& returned = returnMirBlock.terminator.returnValue().value;
  if (returned == zc::none || ZC_ASSERT_NONNULL(returned).place().projections().size() != 0 ||
      ZC_ASSERT_NONNULL(returned).place().local() != join.destination.local()) {
    return zc::none;
  }
  auto i64Maybe = ValueType::integer(IntegerBitWidth::Bit64);
  if (i64Maybe == zc::none) { return zc::none; }
  const ValueType i64Carrier = ZC_REQUIRE_NONNULL(i64Maybe);
  const ValueType pointerCarrier = ValueType::pointer(0);

  // Dense one-based MIR locals with a leading parameter run.
  size_t parameterCount = 0;
  while (parameterCount < caller.locals.size() &&
         caller.locals[parameterCount].kind == mir::MirLocalKind::Parameter) {
    ++parameterCount;
  }
  for (size_t i = 0; i < caller.locals.size(); ++i) {
    if (caller.locals[i].id.ordinal() != i + 1) { return zc::none; }
  }
  const uint32_t handleOrdinal = spawn.destination.local().ordinal();
  const uint32_t answerOrdinal = join.destination.local().ordinal();
  if (handleOrdinal == 0 || handleOrdinal > caller.locals.size() || answerOrdinal == 0 ||
      answerOrdinal > caller.locals.size()) {
    return zc::none;
  }
  const uint32_t thunkSlotOrdinal = static_cast<uint32_t>(caller.locals.size()) + 1;

  zc::Vector<Local> lirParameters;
  for (size_t i = 0; i < parameterCount; ++i) {
    auto carrier = scalarCarrierFor(caller.locals[i].type, semanticTypes);
    if (carrier == zc::none) { return zc::none; }
    lirParameters.add(Local(caller.locals[i].id.ordinal(), ZC_REQUIRE_NONNULL(carrier)));
  }
  zc::Vector<Local> lirLocals;
  for (size_t i = parameterCount; i < caller.locals.size(); ++i) {
    // The spawn destination is the opaque i64 TCB address no matter its nominal
    // Task<i64> MIR type; every other local keeps its own resolved carrier.
    ValueType carrier = i64Carrier;
    if (caller.locals[i].id != spawn.destination.local()) {
      auto resolved = scalarCarrierFor(caller.locals[i].type, semanticTypes);
      if (resolved == zc::none) { return zc::none; }
      carrier = ZC_REQUIRE_NONNULL(resolved);
    }
    lirLocals.add(Local(caller.locals[i].id.ordinal(), carrier));
  }
  // The synthesized thunk-address slot: one beyond the MIR local range.
  lirLocals.add(Local(thunkSlotOrdinal, pointerCarrier));

  // Resolves the declared carrier of one MIR local ordinal across the
  // parameter and local slot runs.
  auto declaredCarrier = [&](uint32_t ordinal) -> zc::Maybe<ValueType> {
    for (const auto& parameter : lirParameters) {
      if (parameter.ordinal() == ordinal) { return parameter.carrier(); }
    }
    for (const auto& local : lirLocals) {
      if (local.ordinal() == ordinal) { return local.carrier(); }
    }
    return zc::none;
  };

  // Block 1: lower the seed initializers the recursive builder emitted before
  // the spawn (StorageLive carries no LIR effect; each Use assign maps one to
  // one onto its destination slot), materialize the thunk address, then invoke
  // the runtime spawn entry. The task-handle and answer locals are written by
  // the task terminators on their normal edges, so the block has no assigns for
  // them.
  zc::Vector<Statement> entryStatements;
  for (const auto& statement : entryMirBlock.statements) {
    if (statement.kind() == mir::MirStatementKind::StorageLive) { continue; }
    if (statement.kind() != mir::MirStatementKind::Assign) { return zc::none; }
    const auto& assignment = statement.assignmentValue();
    if (assignment.destination.projections().size() != 0 ||
        assignment.value.kind() != mir::MirRvalueKind::Use) {
      return zc::none;
    }
    const uint32_t destinationOrdinal = assignment.destination.local().ordinal();
    auto destinationCarrier = declaredCarrier(destinationOrdinal);
    if (destinationCarrier == zc::none) { return zc::none; }
    auto seedOperand =
        lirOperandFor(assignment.value.useValue().operand, ZC_ASSERT_NONNULL(destinationCarrier));
    if (seedOperand == zc::none) { return zc::none; }
    entryStatements.add(
        Statement::assign(destinationOrdinal, zc::mv(ZC_REQUIRE_NONNULL(seedOperand))));
  }
  // The thunk is the second function of this module.
  entryStatements.add(Statement::functionSymbolAddr(thunkSlotOrdinal, /*functionOrdinal=*/2));
  zc::Vector<Operand> spawnArguments;
  spawnArguments.add(Operand::localUse(thunkSlotOrdinal));
  auto argumentOperand = lirOperandFor(spawn.argument, i64Carrier);
  if (argumentOperand == zc::none) { return zc::none; }
  spawnArguments.add(zc::mv(ZC_REQUIRE_NONNULL(argumentOperand)));
  zc::Vector<ValueType> spawnParameterCarriers;
  spawnParameterCarriers.add(pointerCarrier);
  spawnParameterCarriers.add(i64Carrier);
  auto spawnTarget = LirBlockId::fromOrdinal(spawn.normalTarget.ordinal());
  if (spawnTarget == zc::none) { return zc::none; }
  auto spawnExternCall = Terminator::externCall(
      zc::heapString("__zom_task_spawn"), handleOrdinal, zc::mv(spawnArguments), i64Carrier,
      zc::mv(spawnParameterCarriers), ZC_REQUIRE_NONNULL(spawnTarget));
  if (spawnExternCall == zc::none) { return zc::none; }
  auto entryId = LirBlockId::fromOrdinal(entryMirBlock.id.ordinal());
  if (entryId == zc::none) { return zc::none; }
  zc::Vector<BasicBlock> lirBlocks;
  lirBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(entryId), zc::mv(entryStatements),
                           ZC_ASSERT_NONNULL(zc::mv(spawnExternCall))));

  // Block 2: the runtime join entry consumes the moved handle and writes the
  // i64 answer into the join destination, then continues to the return block.
  zc::Vector<Operand> joinArguments;
  joinArguments.add(Operand::localUse(handleOrdinal));
  zc::Vector<ValueType> joinParameterCarriers;
  joinParameterCarriers.add(i64Carrier);
  auto joinTarget = LirBlockId::fromOrdinal(join.normalTarget.ordinal());
  if (joinTarget == zc::none) { return zc::none; }
  auto joinExternCall = Terminator::externCall(
      zc::heapString("__zom_task_join"), answerOrdinal, zc::mv(joinArguments), i64Carrier,
      zc::mv(joinParameterCarriers), ZC_REQUIRE_NONNULL(joinTarget));
  if (joinExternCall == zc::none) { return zc::none; }
  auto joinBlockId = LirBlockId::fromOrdinal(joinMirBlock.id.ordinal());
  if (joinBlockId == zc::none) { return zc::none; }
  lirBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(joinBlockId), zc::Vector<Statement>(),
                           ZC_ASSERT_NONNULL(zc::mv(joinExternCall))));

  // Block 3: return the answer slot the join block initialized.
  auto returnBlockId = LirBlockId::fromOrdinal(returnMirBlock.id.ordinal());
  if (returnBlockId == zc::none) { return zc::none; }
  lirBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(returnBlockId), zc::Vector<Statement>(),
                           Terminator::returnLocal(answerOrdinal)));

  zc::Vector<Function> functions;
  functions.add(Function(caller.owner, moduleEntrySymbol(parameterCount), i64Carrier,
                         zc::mv(lirParameters), zc::mv(lirLocals), zc::mv(lirBlocks)));

  // The thunk lowers independently as the second module function; the
  // FunctionSymbolAddr above resolves its ordinal. It is address-taken only
  // inside this module, so mark it internal: its symbol must not enter the
  // export set or two spawn modules could present duplicate definitions.
  auto thunkModule = lowerGeneralScalarFunction(thunk, semanticTypes);
  if (thunkModule == zc::none) { return zc::none; }
  auto thunkFunctions = ZC_REQUIRE_NONNULL(thunkModule).takeFunctions();
  if (thunkFunctions.size() != 1) { return zc::none; }
  functions.add(zc::mv(thunkFunctions[0]).withLinkage(FunctionLinkage::Internal));

  return Module(zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerCallChainModule(
    const mir::MirFunction& entry, const mir::MirFunction& middle, const mir::MirFunction& leaf,
    const type::SemanticTypeStore& semanticTypes) {
  // Leaf: one block returning a scalar constant, its own parameter, or the
  // result of one scalar arithmetic operation over those leaves. These are the
  // innermost shapes a chain carries.
  if (leaf.kind != mir::MirFunctionKind::Function || leaf.blocks.size() != 1) { return zc::none; }
  auto leafCarrier = integerCarrierFor(leaf.resultType, semanticTypes);
  if (leafCarrier == zc::none) { return zc::none; }
  const auto leafCarrierValue = ZC_REQUIRE_NONNULL(leafCarrier);
  size_t leafParameterCount = 0;
  while (leafParameterCount < leaf.locals.size() &&
         leaf.locals[leafParameterCount].kind == mir::MirLocalKind::Parameter) {
    ++leafParameterCount;
  }
  if (leafParameterCount > kMaxCallArguments) { return zc::none; }
  for (size_t index = 0; index < leafParameterCount; ++index) {
    if (leaf.locals[index].type != leaf.resultType) { return zc::none; }
  }
  auto leafParameterNamed = [&](mir::MirLocalId local) -> bool {
    for (size_t index = 0; index < leafParameterCount; ++index) {
      if (leaf.locals[index].id == local) { return true; }
    }
    return false;
  };
  const auto& leafBlock = leaf.blocks[0];
  if (leafBlock.terminator.kind() != mir::MirTerminatorKind::Return) { return zc::none; }

  // The leaf's single arithmetic operation, when present: one result local, one
  // `Assign` of an Arithmetic rvalue, and a return of that result.
  zc::Maybe<mir::MirLocalId> leafResultLocal;
  zc::Maybe<ArithmeticOp> leafOperation;
  zc::Maybe<Operand> leafLeftOperand;
  zc::Maybe<Operand> leafRightOperand;
  if (leafBlock.statements.size() != 0) {
    if (leaf.locals.size() != leafParameterCount + 1 || leafBlock.statements.size() != 2 ||
        leafBlock.statements[0].kind() != mir::MirStatementKind::StorageLive ||
        leafBlock.statements[1].kind() != mir::MirStatementKind::Assign) {
      return zc::none;
    }
    const auto& resultLocal = leaf.locals[leafParameterCount];
    if (resultLocal.type != leaf.resultType ||
        leafBlock.statements[0].storageLocal() != resultLocal.id) {
      return zc::none;
    }
    const auto& computeAssign = leafBlock.statements[1].assignmentValue();
    if (computeAssign.destination.local() != resultLocal.id ||
        computeAssign.destination.projections().size() != 0 ||
        computeAssign.initialization != mir::MirInitializationKind::Initialize ||
        computeAssign.value.kind() != mir::MirRvalueKind::Arithmetic) {
      return zc::none;
    }
    const auto& arithmetic = computeAssign.value.arithmeticValue();
    auto operation = lirArithmeticOpFor(arithmetic, semanticTypes);
    if (operation == zc::none || arithmetic.resultType != leaf.resultType) { return zc::none; }
    auto leafLeaf = [&](const mir::MirOperand& operand) -> zc::Maybe<Operand> {
      if (operand.kind() == mir::MirOperandKind::Constant) {
        return lirOperandFor(operand, leafCarrierValue);
      }
      if (operand.place().projections().size() != 0) { return zc::none; }
      if (!leafParameterNamed(operand.place().local())) { return zc::none; }
      return Operand::localUse(operand.place().local().ordinal());
    };
    auto leftOperand = leafLeaf(arithmetic.left);
    auto rightOperand = leafLeaf(arithmetic.right);
    if (leftOperand == zc::none || rightOperand == zc::none) { return zc::none; }
    leafResultLocal = resultLocal.id;
    leafOperation = ZC_REQUIRE_NONNULL(operation);
    leafLeftOperand = zc::mv(ZC_ASSERT_NONNULL(leftOperand));
    leafRightOperand = zc::mv(ZC_ASSERT_NONNULL(rightOperand));
  } else if (leaf.locals.size() != leafParameterCount) {
    return zc::none;
  }

  const auto& leafReturn = leafBlock.terminator.returnValue().value;
  if (leafReturn == zc::none) { return zc::none; }
  zc::Maybe<IntegerConstant> leafConstant;
  zc::Maybe<mir::MirLocalId> leafReturnedParameter;
  ZC_IF_SOME(value, leafReturn) {
    if (value.kind() == mir::MirOperandKind::Constant) {
      if (leafBlock.statements.size() != 0 || value.constantValue().type != leaf.resultType) {
        return zc::none;
      }
      const auto integer = value.constantValue().value.integerValue();
      if (integer == zc::none) { return zc::none; }
      auto bits = zeroExtendedBits(ZC_REQUIRE_NONNULL(integer), leafCarrierValue.integerWidth());
      if (bits == zc::none) { return zc::none; }
      leafConstant = IntegerConstant::from(leafCarrierValue, ZC_REQUIRE_NONNULL(bits));
      if (leafConstant == zc::none) { return zc::none; }
    } else if (value.place().projections().size() != 0) {
      return zc::none;
    } else if (leafResultLocal != zc::none) {
      if (value.place().local() != ZC_REQUIRE_NONNULL(leafResultLocal)) { return zc::none; }
    } else {
      if (!leafParameterNamed(value.place().local())) { return zc::none; }
      leafReturnedParameter = value.place().local();
    }
  }

  // One link of the chain: the two-block zero-argument call shape, returning a
  // scalar. Both the outermost entry and the middle forwarding function use it.
  struct Link {
    uint32_t destinationOrdinal;
    uint32_t resultOrdinal;
    zc::Vector<Local> linkLocals;
    zc::Vector<Statement> continuationStatements;
    zc::Vector<Local> parameters;
    zc::Vector<Operand> forwardedArguments;
  };
  auto admitLink = [&](const mir::MirFunction& function, const mir::MirFunction& callee,
                       ValueType carrier) -> zc::Maybe<Link> {
    if (function.kind != mir::MirFunctionKind::Function || function.blocks.size() != 2 ||
        function.resultType != leaf.resultType || function.resultType != callee.resultType) {
      return zc::none;
    }
    size_t parameterCount = 0;
    while (parameterCount < function.locals.size() &&
           function.locals[parameterCount].kind == mir::MirLocalKind::Parameter) {
      ++parameterCount;
    }
    // A link is P leading parameters plus the call temporary and the result.
    if (parameterCount > kMaxCallArguments || function.locals.size() != parameterCount + 2) {
      return zc::none;
    }
    const auto& temporaryLocal = function.locals[parameterCount];
    const auto& resultLocal = function.locals[parameterCount + 1];
    if (temporaryLocal.kind != mir::MirLocalKind::Temporary ||
        resultLocal.kind != mir::MirLocalKind::FunctionResult ||
        temporaryLocal.type != function.resultType || resultLocal.type != function.resultType) {
      return zc::none;
    }
    const auto& linkEntry = function.blocks[0];
    const auto* continuation = mir::findCallContinuation(function, linkEntry);
    if (continuation == nullptr ||
        continuation->terminator.kind() != mir::MirTerminatorKind::Return ||
        linkEntry.terminator.kind() != mir::MirTerminatorKind::Call) {
      return zc::none;
    }
    const auto& call = linkEntry.terminator.callValue();
    // The callee's parameter count bounds the argument list, not this link's.
    if (call.arguments.size() > kMaxCallArguments || call.destination.projections().size() != 0 ||
        call.destination.local() != temporaryLocal.id || call.normalTarget != continuation->id ||
        call.unwindTarget != zc::none || !call.callee.isSourceFor(callee.owner)) {
      return zc::none;
    }
    // Each forwarded argument is a scalar constant or a use of one of this
    // link's own leading parameters: the chain passes values straight through.
    zc::Vector<Operand> forwardedArguments;
    for (const auto& argument : call.arguments) {
      if (argument.kind() == mir::MirOperandKind::Constant) {
        if (argument.constantValue().type != function.resultType) { return zc::none; }
        auto constant = lirOperandFor(argument, carrier);
        if (constant == zc::none) { return zc::none; }
        forwardedArguments.add(zc::mv(ZC_ASSERT_NONNULL(constant)));
        continue;
      }
      if (argument.place().projections().size() != 0) { return zc::none; }
      bool namesLinkParameter = false;
      for (size_t index = 0; index < parameterCount; ++index) {
        if (function.locals[index].id == argument.place().local() &&
            function.locals[index].type == function.resultType) {
          namesLinkParameter = true;
          break;
        }
      }
      if (!namesLinkParameter) { return zc::none; }
      forwardedArguments.add(Operand::localUse(argument.place().local().ordinal()));
    }
    if (linkEntry.statements.size() != 1 ||
        linkEntry.statements[0].kind() != mir::MirStatementKind::StorageLive ||
        linkEntry.statements[0].storageLocal() != temporaryLocal.id) {
      return zc::none;
    }
    if (continuation->statements.size() != 3 ||
        continuation->statements[0].kind() != mir::MirStatementKind::StorageLive ||
        continuation->statements[0].storageLocal() != resultLocal.id ||
        continuation->statements[1].kind() != mir::MirStatementKind::Assign ||
        continuation->statements[2].kind() != mir::MirStatementKind::StorageDead ||
        continuation->statements[2].storageLocal() != temporaryLocal.id) {
      return zc::none;
    }
    const auto& moveAssign = continuation->statements[1].assignmentValue();
    if (moveAssign.initialization != mir::MirInitializationKind::Initialize ||
        moveAssign.destination.local() != resultLocal.id ||
        moveAssign.destination.projections().size() != 0 ||
        moveAssign.value.kind() != mir::MirRvalueKind::Use ||
        moveAssign.value.useValue().operand.kind() != mir::MirOperandKind::Move ||
        moveAssign.value.useValue().operand.place().local() != temporaryLocal.id ||
        moveAssign.value.useValue().operand.place().projections().size() != 0) {
      return zc::none;
    }
    const auto& callReturn = continuation->terminator.returnValue().value;
    if (callReturn == zc::none) { return zc::none; }
    ZC_IF_SOME(value, callReturn) {
      if (value.kind() == mir::MirOperandKind::Constant ||
          value.place().local() != resultLocal.id || value.place().projections().size() != 0) {
        return zc::none;
      }
    }
    zc::Vector<Local> linkParameters;
    for (size_t index = 0; index < parameterCount; ++index) {
      linkParameters.add(Local(function.locals[index].id.ordinal(), carrier));
    }
    zc::Vector<Local> linkLocals;
    linkLocals.add(Local(temporaryLocal.id.ordinal(), carrier));
    linkLocals.add(Local(resultLocal.id.ordinal(), carrier));
    zc::Vector<Statement> loweredContinuation;
    loweredContinuation.add(Statement::assign(resultLocal.id.ordinal(),
                                              Operand::localUse(temporaryLocal.id.ordinal())));
    return Link{temporaryLocal.id.ordinal(), resultLocal.id.ordinal(), zc::mv(linkLocals),
                zc::mv(loweredContinuation), zc::mv(linkParameters),   zc::mv(forwardedArguments)};
  };

  auto entryLink = admitLink(entry, middle, leafCarrierValue);
  if (entryLink == zc::none) { return zc::none; }
  auto middleLink = admitLink(middle, leaf, leafCarrierValue);
  if (middleLink == zc::none) { return zc::none; }
  auto& entryShape = ZC_ASSERT_NONNULL(entryLink);
  auto& middleShape = ZC_ASSERT_NONNULL(middleLink);

  auto linkEntryId = LirBlockId::fromOrdinal(1);
  auto linkContId = LirBlockId::fromOrdinal(2);
  auto leafEntryId = LirBlockId::fromOrdinal(1);
  if (linkEntryId == zc::none || linkContId == zc::none || leafEntryId == zc::none) {
    return zc::none;
  }

  zc::Vector<Function> functions;

  // Function 0: the outermost entry, calling function 1 (the middle).
  {
    zc::Vector<BasicBlock> blocks;
    zc::Vector<Statement> entryStatements;
    auto callTerminator = Terminator::callFunction(
        /*calleeIndex=*/1, entryShape.destinationOrdinal, zc::mv(entryShape.forwardedArguments),
        ZC_REQUIRE_NONNULL(linkContId));
    if (callTerminator == zc::none) { return zc::none; }
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(linkEntryId), zc::mv(entryStatements),
                          ZC_REQUIRE_NONNULL(zc::mv(callTerminator))));
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(linkContId), zc::mv(entryShape.continuationStatements),
                          Terminator::returnLocal(entryShape.resultOrdinal)));
    const size_t entryParameterCount = entryShape.parameters.size();
    functions.add(Function(entry.owner, moduleEntrySymbol(entryParameterCount), leafCarrierValue,
                           zc::mv(entryShape.parameters), zc::mv(entryShape.linkLocals),
                           zc::mv(blocks)));
  }

  // Function 1: the middle, calling function 2 (the leaf).
  {
    zc::Vector<BasicBlock> blocks;
    zc::Vector<Statement> middleStatements;
    auto callTerminator = Terminator::callFunction(
        /*calleeIndex=*/2, middleShape.destinationOrdinal, zc::mv(middleShape.forwardedArguments),
        ZC_REQUIRE_NONNULL(linkContId));
    if (callTerminator == zc::none) { return zc::none; }
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(linkEntryId), zc::mv(middleStatements),
                          ZC_REQUIRE_NONNULL(zc::mv(callTerminator))));
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(linkContId),
                          zc::mv(middleShape.continuationStatements),
                          Terminator::returnLocal(middleShape.resultOrdinal)));
    functions.add(Function(middle.owner, zc::heapString("zom.chain_middle"), leafCarrierValue,
                           zc::mv(middleShape.parameters), zc::mv(middleShape.linkLocals),
                           zc::mv(blocks)));
  }

  // Function 2: the leaf, a single block returning its scalar constant, one of
  // its parameters, or the result of its one arithmetic operation.
  {
    zc::Vector<BasicBlock> blocks;
    zc::Vector<Local> leafParameters;
    for (size_t index = 0; index < leafParameterCount; ++index) {
      leafParameters.add(Local(leaf.locals[index].id.ordinal(), leafCarrierValue));
    }
    zc::Vector<Local> leafBodyLocals;
    ZC_IF_SOME(resultLocal, leafResultLocal) {
      leafBodyLocals.add(Local(resultLocal.ordinal(), leafCarrierValue));
      zc::Vector<Statement> leafStatements;
      leafStatements.add(Statement::arithmetic(resultLocal.ordinal(),
                                               ZC_REQUIRE_NONNULL(leafOperation),
                                               zc::mv(ZC_REQUIRE_NONNULL(leafLeftOperand)),
                                               zc::mv(ZC_REQUIRE_NONNULL(leafRightOperand))));
      blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(leafEntryId), zc::mv(leafStatements),
                            Terminator::returnLocal(resultLocal.ordinal())));
    }
    if (blocks.empty()) {
      ZC_IF_SOME(parameterId, leafReturnedParameter) {
        blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(leafEntryId),
                              Terminator::returnLocal(parameterId.ordinal())));
      }
    }
    if (blocks.empty()) {
      blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(leafEntryId),
                            Terminator::returnInteger(ZC_REQUIRE_NONNULL(leafConstant))));
    }
    functions.add(Function(leaf.owner, zc::heapString("zom.chain_leaf"), leafCarrierValue,
                           zc::mv(leafParameters), zc::mv(leafBodyLocals), zc::mv(blocks)));
  }

  return Module(zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerCallModuleWithLeaf(
    const mir::MirFunction& caller, const mir::MirFunction& callee, const mir::MirFunction& leaf,
    const type::SemanticTypeStore& semanticTypes) {
  // Callee: the scalar constant-return shape (no locals, one block returning an
  // integer constant), identical to the zero-argument call callee.
  if (callee.kind != mir::MirFunctionKind::Function || callee.locals.size() != 0 ||
      callee.blocks.size() != 1) {
    return zc::none;
  }
  auto calleeCarrier = integerCarrierFor(callee.resultType, semanticTypes);
  if (calleeCarrier == zc::none) { return zc::none; }
  const auto calleeCarrierValue = ZC_REQUIRE_NONNULL(calleeCarrier);
  const auto& calleeBlock = callee.blocks[0];
  if (calleeBlock.statements.size() != 0 ||
      calleeBlock.terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& calleeReturn = calleeBlock.terminator.returnValue().value;
  if (calleeReturn == zc::none) { return zc::none; }
  zc::Maybe<IntegerConstant> calleeConstant;
  ZC_IF_SOME(value, calleeReturn) {
    if (value.kind() != mir::MirOperandKind::Constant ||
        value.constantValue().type != callee.resultType) {
      return zc::none;
    }
    const auto integer = value.constantValue().value.integerValue();
    if (integer == zc::none) { return zc::none; }
    auto bits = zeroExtendedBits(ZC_REQUIRE_NONNULL(integer), calleeCarrierValue.integerWidth());
    if (bits == zc::none) { return zc::none; }
    calleeConstant = IntegerConstant::from(calleeCarrierValue, ZC_REQUIRE_NONNULL(bits));
  }
  if (calleeConstant == zc::none) { return zc::none; }

  // Leaf: the same scalar constant-return shape, but referenced by no call. It is
  // an independent module-local function emitted alongside the caller/callee pair.
  if (leaf.kind != mir::MirFunctionKind::Function || leaf.locals.size() != 0 ||
      leaf.blocks.size() != 1) {
    return zc::none;
  }
  auto leafCarrier = integerCarrierFor(leaf.resultType, semanticTypes);
  if (leafCarrier == zc::none) { return zc::none; }
  const auto leafCarrierValue = ZC_REQUIRE_NONNULL(leafCarrier);
  const auto& leafBlock = leaf.blocks[0];
  if (leafBlock.statements.size() != 0 ||
      leafBlock.terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& leafReturn = leafBlock.terminator.returnValue().value;
  if (leafReturn == zc::none) { return zc::none; }
  zc::Maybe<IntegerConstant> leafConstant;
  ZC_IF_SOME(value, leafReturn) {
    if (value.kind() != mir::MirOperandKind::Constant ||
        value.constantValue().type != leaf.resultType) {
      return zc::none;
    }
    const auto integer = value.constantValue().value.integerValue();
    if (integer == zc::none) { return zc::none; }
    auto bits = zeroExtendedBits(ZC_REQUIRE_NONNULL(integer), leafCarrierValue.integerWidth());
    if (bits == zc::none) { return zc::none; }
    leafConstant = IntegerConstant::from(leafCarrierValue, ZC_REQUIRE_NONNULL(bits));
  }
  if (leafConstant == zc::none) { return zc::none; }

  // Caller: P leading parameter locals then one integer result local, two blocks
  // (entry StorageLive(result) + zero-argument Call, continuation Return). The
  // call must target the identified callee, never the leaf.
  if (caller.kind != mir::MirFunctionKind::Function || caller.locals.size() < 1 ||
      caller.blocks.size() != 2 || caller.resultType != callee.resultType) {
    return zc::none;
  }
  const size_t callerParameterCount = caller.locals.size() - 1;
  for (size_t p = 0; p < callerParameterCount; ++p) {
    if (caller.locals[p].kind != mir::MirLocalKind::Parameter) { return zc::none; }
  }
  const auto& resultLocal = caller.locals[callerParameterCount];
  if (resultLocal.type != caller.resultType) { return zc::none; }
  auto callerCarrier = integerCarrierFor(caller.resultType, semanticTypes);
  if (callerCarrier == zc::none) { return zc::none; }
  const auto callerCarrierValue = ZC_REQUIRE_NONNULL(callerCarrier);
  const uint32_t resultOrdinal = resultLocal.id.ordinal();

  const auto& entry = caller.blocks[0];
  const auto* continuation = mir::findCallContinuation(caller, entry);
  if (continuation == nullptr) { return zc::none; }
  if (entry.statements.size() != 1 ||
      entry.statements[0].kind() != mir::MirStatementKind::StorageLive ||
      entry.statements[0].storageLocal() != resultLocal.id ||
      entry.terminator.kind() != mir::MirTerminatorKind::Call) {
    return zc::none;
  }
  const auto& call = entry.terminator.callValue();
  if (call.arguments.size() != 0 || call.destination.local() != resultLocal.id ||
      call.destination.projections().size() != 0 || call.normalTarget != continuation->id ||
      call.unwindTarget != zc::none) {
    return zc::none;
  }
  // The call's target definition must be the identified callee; the leaf is never
  // a call target, so a caller pointing at the leaf's owner is rejected here.
  if (!call.callee.isSourceFor(callee.owner)) { return zc::none; }
  if (continuation->statements.size() != 0 ||
      continuation->terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& continuationReturn = continuation->terminator.returnValue().value;
  if (continuationReturn == zc::none) { return zc::none; }
  bool returnsResult = false;
  ZC_IF_SOME(value, continuationReturn) {
    returnsResult = value.kind() != mir::MirOperandKind::Constant &&
                    value.place().local() == resultLocal.id &&
                    value.place().projections().size() == 0;
  }
  if (!returnsResult) { return zc::none; }

  auto callerEntryId = LirBlockId::fromOrdinal(1);
  auto callerContId = LirBlockId::fromOrdinal(2);
  auto calleeEntryId = LirBlockId::fromOrdinal(1);
  auto leafEntryId = LirBlockId::fromOrdinal(1);
  if (callerEntryId == zc::none || callerContId == zc::none || calleeEntryId == zc::none ||
      leafEntryId == zc::none) {
    return zc::none;
  }

  zc::Vector<Function> functions;

  // Function 0: the caller. Its call targets function index 1 (the callee) in the
  // fixed emission order below; the leaf at index 2 is never referenced. The
  // calleeIndex is the emission-order position, not the MIR array position.
  {
    zc::Vector<BasicBlock> callerBlocks;
    zc::Vector<Statement> entryStatements;
    zc::Vector<Operand> noArguments;
    auto callTerminator = Terminator::callFunction(
        /*calleeIndex=*/1, resultOrdinal, zc::mv(noArguments), ZC_REQUIRE_NONNULL(callerContId));
    if (callTerminator == zc::none) { return zc::none; }
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerEntryId), zc::mv(entryStatements),
                                ZC_REQUIRE_NONNULL(zc::mv(callTerminator))));
    zc::Vector<Statement> contStatements;
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerContId), zc::mv(contStatements),
                                Terminator::returnLocal(resultOrdinal)));
    zc::Vector<Local> parameters;
    for (size_t p = 0; p < callerParameterCount; ++p) {
      auto carrier = integerCarrierFor(caller.locals[p].type, semanticTypes);
      if (carrier == zc::none) { return zc::none; }
      parameters.add(Local(caller.locals[p].id.ordinal(), ZC_REQUIRE_NONNULL(carrier)));
    }
    zc::Vector<Local> locals;
    locals.add(Local(resultOrdinal, callerCarrierValue));
    functions.add(Function(caller.owner, moduleEntrySymbol(callerParameterCount),
                           callerCarrierValue, zc::mv(parameters), zc::mv(locals),
                           zc::mv(callerBlocks)));
  }

  // Function 1: the callee, a single block returning its integer constant.
  {
    zc::Vector<BasicBlock> calleeBlocks;
    calleeBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(calleeEntryId),
                                Terminator::returnInteger(ZC_REQUIRE_NONNULL(calleeConstant))));
    functions.add(Function(callee.owner, zc::heapString("zom.callee"), calleeCarrierValue,
                           zc::mv(calleeBlocks)));
  }

  // Function 2: the standalone leaf, a single block returning its integer
  // constant. It calls nothing and is called by nothing.
  {
    zc::Vector<BasicBlock> leafBlocks;
    leafBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(leafEntryId),
                              Terminator::returnInteger(ZC_REQUIRE_NONNULL(leafConstant))));
    functions.add(
        Function(leaf.owner, zc::heapString("zom.leaf"), leafCarrierValue, zc::mv(leafBlocks)));
  }

  return Module(zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerReceiverCallModule(
    const mir::MirFunction& caller, const mir::MirFunction& callee,
    const type::SemanticTypeStore& semanticTypes) {
  // Callee: a Method-sourced function whose first parameter local is the
  // receiver reference parameter (shared or mutable). It admits exactly one
  // block with one of:
  // (A) a scalar-constant return and no ordinary parameters (the
  //     literal-method slice),
  // (B) a [Dereference, Field] place-use of the receiver and no ordinary
  //     parameters (the `this.field` read slice),
  // (C) exactly one ordinary integer parameter local returned bare (the
  //     parameter-return method slice), or
  // (E) one user local StorageLive'd and Initialize-assigned a constant that
  //     is then returned bare (the constant-local fold; the local and its
  //     statements fold away, leaving a constant-return callee).
  if (callee.kind != mir::MirFunctionKind::Function ||
      callee.sourceDefinitionKind != identity::DefinitionKind::Method ||
      (callee.locals.size() != 1 && callee.locals.size() != 2 && callee.locals.size() != 3) ||
      callee.blocks.size() != 1) {
    // The one multi-block callee shape is the shared-receiver method
    // conditional: a receiver pointer plus one bool ordinary parameter, a
    // FunctionResult local, and a four-block diamond returning literal arms.
    if (callee.kind == mir::MirFunctionKind::Function &&
        callee.sourceDefinitionKind == identity::DefinitionKind::Method &&
        callee.locals.size() == 3 && callee.blocks.size() == 4) {
      return lowerReceiverConditionalCallModule(caller, callee, semanticTypes);
    }
    return zc::none;
  }
  const auto& receiverLocal = callee.locals[0];
  if (receiverLocal.kind != mir::MirLocalKind::Parameter) { return zc::none; }
  auto calleeReceiverMutable = receiverReferenceIsMutable(receiverLocal.type, semanticTypes);
  if (calleeReceiverMutable == zc::none) { return zc::none; }
  const bool calleeIsMutable = ZC_ASSERT_NONNULL(calleeReceiverMutable);
  auto receiverCarrier = receiverPointerCarrier(receiverLocal.type, semanticTypes);
  if (receiverCarrier == zc::none) { return zc::none; }
  const auto receiverCarrierValue = ZC_REQUIRE_NONNULL(receiverCarrier);
  auto calleeCarrier = integerCarrierFor(callee.resultType, semanticTypes);
  if (calleeCarrier == zc::none) { return zc::none; }
  const auto calleeCarrierValue = ZC_REQUIRE_NONNULL(calleeCarrier);
  // Every trailing parameter local must be an integer-typed parameter; their
  // carriers become the callee LIR parameter carriers in ordinal order. The one
  // alternative trailing layout is a single UserLocal initialized from a
  // constant and returned bare: the constant-local fold, whose body folds to a
  // constant return and whose user local never becomes an LIR slot.
  zc::Vector<ValueType> ordinaryCarriers;
  bool calleeConstLocalFold = false;
  // Case F: `fn m(this, p) -> T { return p OP <literal|p>; }`. The locals are
  // the receiver parameter, one ordinary integer parameter, and a FunctionResult
  // local; the one block stores the result live then assigns the arithmetic
  // rvalue and returns the result local. Detected after the callee block is
  // read below.
  bool calleeArithmetic = false;
  zc::Maybe<ArithmeticOp> calleeArithmeticOp;
  zc::Maybe<Operand> calleeArithmeticLeft;
  zc::Maybe<Operand> calleeArithmeticRight;
  uint32_t calleeArithmeticResultOrdinal = 0;
  // Case G: `fn m(this) -> T { return this.<field> OP <literal>; }`. The locals
  // are the receiver parameter and a FunctionResult; the one block stores the
  // result live then assigns an arithmetic rvalue whose one operand is a
  // [Dereference, Field] place-use of the receiver and whose other operand is a
  // constant. The field is first loaded into a synthesized slot and then fed to
  // the arithmetic statement.
  bool calleeFieldArithmetic = false;
  zc::Maybe<ArithmeticOp> calleeFieldArithmeticOp;
  zc::Maybe<Operand> calleeFieldArithmeticLeft;
  zc::Maybe<Operand> calleeFieldArithmeticRight;
  uint32_t calleeFieldArithmeticFieldOrdinal = 0;
  uint32_t calleeFieldArithmeticResultOrdinal = 0;

  const auto& calleeBlock = callee.blocks[0];
  if (calleeBlock.terminator.kind() != mir::MirTerminatorKind::Return) { return zc::none; }

  if (callee.locals.size() == 3 && callee.locals[1].kind == mir::MirLocalKind::Parameter &&
      callee.locals[2].kind == mir::MirLocalKind::FunctionResult &&
      callee.locals[1].id.ordinal() == receiverLocal.id.ordinal() + 1 &&
      callee.locals[2].id.ordinal() == receiverLocal.id.ordinal() + 2 &&
      calleeBlock.statements.size() == 2 &&
      calleeBlock.statements[0].kind() == mir::MirStatementKind::StorageLive &&
      calleeBlock.statements[0].storageLocal() == callee.locals[2].id &&
      calleeBlock.statements[1].kind() == mir::MirStatementKind::Assign) {
    const auto& arithmeticAssignment = calleeBlock.statements[1].assignmentValue();
    if (arithmeticAssignment.destination.local() == callee.locals[2].id &&
        arithmeticAssignment.destination.projections().size() == 0 &&
        arithmeticAssignment.initialization == mir::MirInitializationKind::Initialize &&
        arithmeticAssignment.value.kind() == mir::MirRvalueKind::Arithmetic) {
      const auto& arithmetic = arithmeticAssignment.value.arithmeticValue();
      auto op = lirArithmeticOpFor(arithmetic, semanticTypes);
      auto ordinaryCarrier = integerCarrierFor(callee.locals[1].type, semanticTypes);
      auto left = lirOperandFor(arithmetic.left, ZC_REQUIRE_NONNULL(ordinaryCarrier));
      auto right = lirOperandFor(arithmetic.right, ZC_REQUIRE_NONNULL(ordinaryCarrier));
      const auto& terminatorReturn = calleeBlock.terminator.returnValue().value;
      bool returnsResult = false;
      ZC_IF_SOME(returned, terminatorReturn) {
        returnsResult = returned.kind() != mir::MirOperandKind::Constant &&
                        returned.place().local() == callee.locals[2].id &&
                        returned.place().projections().size() == 0;
      }
      if (op != zc::none && ordinaryCarrier != zc::none && left != zc::none && right != zc::none &&
          callee.resultType == callee.locals[2].type &&
          callee.resultType == callee.locals[1].type && returnsResult) {
        calleeArithmetic = true;
        calleeArithmeticOp = op;
        calleeArithmeticLeft = zc::mv(left);
        calleeArithmeticRight = zc::mv(right);
        calleeArithmeticResultOrdinal = callee.locals[2].id.ordinal();
        ordinaryCarriers.add(ZC_REQUIRE_NONNULL(ordinaryCarrier));
      }
    }
  }
  // Case G detection: two locals (receiver parameter, FunctionResult) and one
  // block whose storage-live/assign pair initializes the result from an
  // arithmetic rvalue over a projected receiver field and a constant.
  if (!calleeArithmetic && callee.locals.size() == 2 &&
      callee.locals[1].kind == mir::MirLocalKind::FunctionResult &&
      callee.locals[1].id.ordinal() == receiverLocal.id.ordinal() + 1 &&
      calleeBlock.statements.size() == 2 &&
      calleeBlock.statements[0].kind() == mir::MirStatementKind::StorageLive &&
      calleeBlock.statements[0].storageLocal() == callee.locals[1].id &&
      calleeBlock.statements[1].kind() == mir::MirStatementKind::Assign) {
    const auto& fieldAssignment = calleeBlock.statements[1].assignmentValue();
    if (fieldAssignment.destination.local() == callee.locals[1].id &&
        fieldAssignment.destination.projections().size() == 0 &&
        fieldAssignment.initialization == mir::MirInitializationKind::Initialize &&
        fieldAssignment.value.kind() == mir::MirRvalueKind::Arithmetic) {
      const auto& arithmetic = fieldAssignment.value.arithmeticValue();
      auto op = lirArithmeticOpFor(arithmetic, semanticTypes);
      auto isReceiverFieldUse = [&](const mir::MirOperand& operand) -> bool {
        return operand.kind() != mir::MirOperandKind::Constant &&
               operand.place().local() == receiverLocal.id &&
               operand.place().rootType() == receiverLocal.type &&
               operand.place().resultType() == callee.resultType &&
               operand.place().projections().size() == 2 &&
               operand.place().projections()[0].kind() == mir::MirProjectionKind::Dereference &&
               operand.place().projections()[0].inputType() == receiverLocal.type &&
               operand.place().projections()[1].kind() == mir::MirProjectionKind::Field &&
               operand.place().projections()[1].resultType() == callee.resultType;
      };
      auto constOperand = [&](const mir::MirOperand& operand) -> zc::Maybe<IntegerConstant> {
        if (operand.kind() != mir::MirOperandKind::Constant ||
            operand.constantValue().type != callee.resultType) {
          return zc::none;
        }
        auto integer = operand.constantValue().value.integerValue();
        if (integer == zc::none) return zc::none;
        auto bits =
            zeroExtendedBits(ZC_REQUIRE_NONNULL(integer), calleeCarrierValue.integerWidth());
        if (bits == zc::none) return zc::none;
        return IntegerConstant::from(calleeCarrierValue, ZC_REQUIRE_NONNULL(bits));
      };
      const bool fieldIsLeft = isReceiverFieldUse(arithmetic.left);
      const bool fieldIsRight = isReceiverFieldUse(arithmetic.right);
      auto constantValue =
          fieldIsLeft ? constOperand(arithmetic.right) : constOperand(arithmetic.left);
      const auto& terminatorReturn = calleeBlock.terminator.returnValue().value;
      bool returnsResult = false;
      ZC_IF_SOME(returned, terminatorReturn) {
        returnsResult = returned.kind() != mir::MirOperandKind::Constant &&
                        returned.place().local() == callee.locals[1].id &&
                        returned.place().projections().size() == 0;
      }
      if (op != zc::none && fieldIsLeft != fieldIsRight && constantValue != zc::none &&
          callee.resultType == callee.locals[1].type && returnsResult) {
        const uint32_t fieldOrdinal = receiverLocal.id.ordinal() + 1;
        const uint32_t resultOrdinal = receiverLocal.id.ordinal() + 2;
        Operand fieldUse = Operand::localUse(fieldOrdinal);
        Operand constantUse = Operand::constant(ZC_REQUIRE_NONNULL(constantValue));
        calleeFieldArithmetic = true;
        calleeFieldArithmeticOp = op;
        calleeFieldArithmeticLeft = fieldIsLeft ? zc::mv(fieldUse) : zc::mv(constantUse);
        calleeFieldArithmeticRight = fieldIsLeft ? zc::mv(constantUse) : zc::mv(fieldUse);
        calleeFieldArithmeticFieldOrdinal = fieldOrdinal;
        calleeFieldArithmeticResultOrdinal = resultOrdinal;
      }
    }
  }
  // The arithmetic case recorded its ordinary carrier above; the constant-local
  // fold contributes none; every other trailing local is an ordinary parameter.
  if (!calleeArithmetic && !calleeFieldArithmetic && callee.locals.size() == 2 &&
      callee.locals[1].kind == mir::MirLocalKind::UserLocal &&
      callee.locals[1].id.ordinal() == receiverLocal.id.ordinal() + 1) {
    calleeConstLocalFold = true;
  } else if (!calleeArithmetic && !calleeFieldArithmetic) {
    for (size_t i = 1; i < callee.locals.size(); ++i) {
      const auto& parameterLocal = callee.locals[i];
      if (parameterLocal.kind != mir::MirLocalKind::Parameter ||
          parameterLocal.id.ordinal() != receiverLocal.id.ordinal() + i) {
        return zc::none;
      }
      auto carrier = integerCarrierFor(parameterLocal.type, semanticTypes);
      if (carrier == zc::none) { return zc::none; }
      ordinaryCarriers.add(ZC_REQUIRE_NONNULL(carrier));
    }
  }
  if (calleeBlock.statements.size() >
      (calleeArithmetic || calleeFieldArithmetic || calleeConstLocalFold ? 2 : 1)) {
    return zc::none;
  }
  const auto& calleeReturn = calleeBlock.terminator.returnValue().value;
  if (calleeReturn == zc::none) { return zc::none; }
  zc::Maybe<IntegerConstant> calleeConstant;
  bool calleeFieldRead = false;
  bool calleeFieldWriteRead = false;
  zc::Maybe<IntegerConstant> calleeWriteConstant;
  zc::Maybe<uint32_t> calleeReturnParameterOrdinal;
  if (calleeArithmetic) {
    // The arithmetic shape is validated structurally above; the return place is
    // the FunctionResult local and no further return classification applies.
  } else if (calleeFieldArithmetic) {
    // The field-arithmetic shape is validated structurally above; the return
    // place is its FunctionResult local.
  } else ZC_IF_SOME(value, calleeReturn) {
    if (value.kind() == mir::MirOperandKind::Constant) {
      // The literal-method body carries no ordinary parameters.
      if (callee.locals.size() != 1 || calleeBlock.statements.size() != 0) { return zc::none; }
      if (value.constantValue().type != callee.resultType) { return zc::none; }
      const auto integer = value.constantValue().value.integerValue();
      if (integer == zc::none) { return zc::none; }
      auto bits = zeroExtendedBits(ZC_REQUIRE_NONNULL(integer), calleeCarrierValue.integerWidth());
      if (bits == zc::none) { return zc::none; }
      calleeConstant = IntegerConstant::from(calleeCarrierValue, ZC_REQUIRE_NONNULL(bits));
    } else {
      const auto& place = value.place();
      bool projectedReceiverPlace =
          place.projections().size() == 2 && place.local() == receiverLocal.id &&
          place.rootType() == receiverLocal.type && place.resultType() == callee.resultType &&
          place.projections()[0].kind() == mir::MirProjectionKind::Dereference &&
          place.projections()[0].inputType() == receiverLocal.type &&
          place.projections()[1].kind() == mir::MirProjectionKind::Field &&
          place.projections()[1].resultType() == callee.resultType;
      if (projectedReceiverPlace && calleeBlock.statements.size() == 1) {
        // Case D: `this.field = <constant>; return this.field;` on a mutable
        // receiver. The single statement Overwrites the same projected place
        // with a constant use, and the return reads that place back.
        if (callee.locals.size() != 1 || !calleeIsMutable) { return zc::none; }
        const auto& write = calleeBlock.statements[0];
        if (write.kind() != mir::MirStatementKind::Assign) { return zc::none; }
        const auto& assignment = write.assignmentValue();
        const auto& destination = assignment.destination;
        if (assignment.initialization != mir::MirInitializationKind::Overwrite ||
            assignment.value.kind() != mir::MirRvalueKind::Use ||
            assignment.value.useValue().operand.kind() != mir::MirOperandKind::Constant ||
            destination.local() != place.local() || destination.rootType() != place.rootType() ||
            destination.resultType() != place.resultType() ||
            destination.projections().size() != place.projections().size()) {
          return zc::none;
        }
        for (size_t p = 0; p < destination.projections().size(); ++p) {
          const auto& wantedProjection = place.projections()[p];
          const auto& actualProjection = destination.projections()[p];
          if (actualProjection.kind() != wantedProjection.kind() ||
              actualProjection.inputType() != wantedProjection.inputType() ||
              actualProjection.resultType() != wantedProjection.resultType()) {
            return zc::none;
          }
          if (actualProjection.kind() == mir::MirProjectionKind::Field &&
              actualProjection.fieldValue().field != wantedProjection.fieldValue().field) {
            return zc::none;
          }
        }
        const auto& writeOperand = assignment.value.useValue().operand;
        if (writeOperand.constantValue().type != callee.resultType) { return zc::none; }
        const auto writeInteger = writeOperand.constantValue().value.integerValue();
        if (writeInteger == zc::none) { return zc::none; }
        auto writeBits =
            zeroExtendedBits(ZC_REQUIRE_NONNULL(writeInteger), calleeCarrierValue.integerWidth());
        if (writeBits == zc::none) { return zc::none; }
        calleeWriteConstant =
            IntegerConstant::from(calleeCarrierValue, ZC_REQUIRE_NONNULL(writeBits));
        calleeFieldWriteRead = true;
      } else if (projectedReceiverPlace && calleeBlock.statements.size() == 0) {
        // Case B carries no ordinary parameters: the synthesized result slot
        // ordinal would otherwise collide with the first parameter ordinal.
        if (callee.locals.size() != 1) { return zc::none; }
        calleeFieldRead = true;
      } else if (calleeConstLocalFold && place.projections().size() == 0 &&
                 calleeBlock.statements.size() == 2) {
        // Case E: `let x = <constant>; return x;` on a receiver method. The
        // single user local is StorageLive'd then Initialize-assigned the
        // returned constant; the body folds to a constant return and the user
        // local never becomes an LIR slot.
        const auto& userLocal = callee.locals[1];
        const auto& live = calleeBlock.statements[0];
        const auto& initialize = calleeBlock.statements[1];
        if (live.kind() != mir::MirStatementKind::StorageLive ||
            live.storageLocal() != userLocal.id ||
            initialize.kind() != mir::MirStatementKind::Assign ||
            initialize.assignmentValue().initialization != mir::MirInitializationKind::Initialize ||
            initialize.assignmentValue().destination.local() != userLocal.id ||
            initialize.assignmentValue().destination.projections().size() != 0 ||
            initialize.assignmentValue().value.kind() != mir::MirRvalueKind::Use ||
            initialize.assignmentValue().value.useValue().operand.kind() !=
                mir::MirOperandKind::Constant ||
            place.local() != userLocal.id || place.rootType() != userLocal.type ||
            place.resultType() != callee.resultType) {
          return zc::none;
        }
        const auto& foldedOperand =
            initialize.assignmentValue().value.useValue().operand.constantValue();
        if (foldedOperand.type != callee.resultType) { return zc::none; }
        const auto foldedInteger = foldedOperand.value.integerValue();
        if (foldedInteger == zc::none) { return zc::none; }
        auto foldedBits =
            zeroExtendedBits(ZC_REQUIRE_NONNULL(foldedInteger), calleeCarrierValue.integerWidth());
        if (foldedBits == zc::none) { return zc::none; }
        calleeConstant = IntegerConstant::from(calleeCarrierValue, ZC_REQUIRE_NONNULL(foldedBits));
      } else if (place.projections().size() == 0 && callee.locals.size() == 2) {
        // Case C: the single ordinary parameter at ordinal receiver + 1.
        const auto& parameterLocal = callee.locals[1];
        if (parameterLocal.kind != mir::MirLocalKind::Parameter ||
            place.local() != parameterLocal.id || place.rootType() != parameterLocal.type ||
            place.resultType() != callee.resultType) {
          return zc::none;
        }
        calleeReturnParameterOrdinal = parameterLocal.id.ordinal();
      } else {
        return zc::none;
      }
    }
  }
  if (!calleeArithmetic && !calleeFieldArithmetic && calleeConstant == zc::none &&
      !calleeFieldRead && !calleeFieldWriteRead && calleeReturnParameterOrdinal == zc::none) {
    return zc::none;
  }

  // Caller: one aggregate-initialized owner local, one receiver borrow
  // temporary whose mutability matches the callee receiver, and one call result
  // temporary; two blocks (Call then Return).
  if (caller.kind != mir::MirFunctionKind::Function ||
      caller.sourceDefinitionKind != identity::DefinitionKind::Function ||
      caller.locals.size() != 3 || caller.blocks.size() != 2 ||
      caller.resultType != callee.resultType) {
    return zc::none;
  }
  const auto& ownerLocal = caller.locals[0];
  const auto& borrowTemporary = caller.locals[1];
  const auto& resultTemporary = caller.locals[2];
  if (ownerLocal.kind != mir::MirLocalKind::UserLocal ||
      borrowTemporary.kind != mir::MirLocalKind::Temporary ||
      resultTemporary.kind != mir::MirLocalKind::Temporary) {
    return zc::none;
  }
  auto callerBorrowMutable = receiverReferenceIsMutable(borrowTemporary.type, semanticTypes);
  if (callerBorrowMutable == zc::none) { return zc::none; }
  const bool callerIsMutable = ZC_ASSERT_NONNULL(callerBorrowMutable);
  // The caller's borrow mode must agree with the callee's receiver mode; a
  // shared call into a mutable receiver or vice versa is an invalid lowering.
  if (callerIsMutable != calleeIsMutable) { return zc::none; }
  auto callerCarrier = integerCarrierFor(caller.resultType, semanticTypes);
  if (callerCarrier == zc::none) { return zc::none; }
  const auto callerCarrierValue = ZC_REQUIRE_NONNULL(callerCarrier);

  const auto& entry = caller.blocks[0];
  const auto* continuation = mir::findCallContinuation(caller, entry);
  if (continuation == nullptr) { return zc::none; }
  if (entry.statements.size() != 5 || entry.terminator.kind() != mir::MirTerminatorKind::Call ||
      continuation->statements.size() != 0 ||
      continuation->terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  if (entry.statements[0].kind() != mir::MirStatementKind::StorageLive ||
      entry.statements[0].storageLocal() != ownerLocal.id ||
      entry.statements[1].kind() != mir::MirStatementKind::Assign ||
      entry.statements[2].kind() != mir::MirStatementKind::StorageLive ||
      entry.statements[2].storageLocal() != borrowTemporary.id ||
      entry.statements[3].kind() != mir::MirStatementKind::BorrowCreation ||
      entry.statements[4].kind() != mir::MirStatementKind::StorageLive ||
      entry.statements[4].storageLocal() != resultTemporary.id) {
    return zc::none;
  }
  // The owner initializer is either a one-element nominal aggregate of a scalar
  // constant (struct literal) or a scalar constant directly (enum variant
  // discriminant). Its value folds into the owner slot either way.
  const auto& initialization = entry.statements[1].assignmentValue();
  if (initialization.initialization != mir::MirInitializationKind::Initialize ||
      initialization.destination.local() != ownerLocal.id ||
      initialization.destination.projections().size() != 0 ||
      (initialization.value.kind() != mir::MirRvalueKind::NominalAggregate &&
       initialization.value.kind() != mir::MirRvalueKind::Use)) {
    return zc::none;
  }
  zc::Maybe<Operand> ownerConstant;
  zc::Maybe<ValueType> ownerCarrierValue;
  if (initialization.value.kind() == mir::MirRvalueKind::NominalAggregate) {
    const auto& aggregate = initialization.value.nominalAggregateValue();
    if (aggregate.type != ownerLocal.type || aggregate.elements.size() != 1) { return zc::none; }
    const auto& elementOperand = aggregate.elements[0].operand;
    if (elementOperand.kind() != mir::MirOperandKind::Constant) { return zc::none; }
    // The one-field owner struct folds to the scalar carrier of its element.
    auto ownerCarrier = integerCarrierFor(elementOperand.constantValue().type, semanticTypes);
    if (ownerCarrier == zc::none) { return zc::none; }
    ownerCarrierValue = ZC_REQUIRE_NONNULL(ownerCarrier);
    ownerConstant = lirOperandFor(elementOperand, ZC_REQUIRE_NONNULL(ownerCarrierValue));
  } else {
    // A scalar enum variant discriminant folds directly to the enum carrier.
    const auto& useValue = initialization.value.useValue();
    if (useValue.operand.kind() != mir::MirOperandKind::Constant) { return zc::none; }
    auto ownerCarrier = enumCarrierFor(useValue.operand.constantValue().type, semanticTypes);
    if (ownerCarrier == zc::none) { return zc::none; }
    ownerCarrierValue = ZC_REQUIRE_NONNULL(ownerCarrier);
    ownerConstant = lirOperandFor(useValue.operand, ZC_REQUIRE_NONNULL(ownerCarrierValue));
  }
  if (ownerConstant == zc::none) { return zc::none; }

  const auto& borrow = entry.statements[3].borrowCreationValue();
  const auto expectedBorrowKind =
      callerIsMutable ? mir::MirBorrowKind::Mutable : mir::MirBorrowKind::Shared;
  if (borrow.kind != expectedBorrowKind || borrow.destination.local() != borrowTemporary.id ||
      borrow.destination.projections().size() != 0 || borrow.source.local() != ownerLocal.id ||
      borrow.source.projections().size() != 0) {
    return zc::none;
  }

  const auto& mirCall = entry.terminator.callValue();
  const size_t ordinaryParameterCount = ordinaryCarriers.size();
  const auto expectedEffectKind = callerIsMutable ? mir::MirCallEffectKind::ActivateMutableReceiver
                                                  : mir::MirCallEffectKind::NoActivation;
  if (!mirCall.callee.isSourceFor(callee.owner) ||
      mirCall.arguments.size() != 1 + ordinaryParameterCount ||
      mirCall.effect.kind() != expectedEffectKind ||
      mirCall.destination.local() != resultTemporary.id ||
      mirCall.destination.projections().size() != 0 || mirCall.normalTarget != continuation->id ||
      mirCall.unwindTarget != zc::none) {
    return zc::none;
  }
  if (callerIsMutable) {
    // The activation targets the receiver borrow temporary.
    auto activated = mirCall.effect.activatedMutableReceiver();
    if (activated == zc::none || ZC_ASSERT_NONNULL(activated) != borrowTemporary.id) {
      return zc::none;
    }
  }
  const auto& receiverArgument = mirCall.arguments[0];
  if (receiverArgument.kind() == mir::MirOperandKind::Constant ||
      receiverArgument.place().local() != borrowTemporary.id ||
      receiverArgument.place().projections().size() != 0) {
    return zc::none;
  }
  // Every trailing call argument is an integer constant matching the callee's
  // ordinary parameter carrier; place arguments ride a later slice.
  zc::Vector<Operand> extraArguments;
  for (size_t i = 0; i < ordinaryParameterCount; ++i) {
    const auto& argument = mirCall.arguments[1 + i];
    if (argument.kind() != mir::MirOperandKind::Constant ||
        argument.constantValue().type != callee.locals[1 + i].type) {
      return zc::none;
    }
    auto argumentOperand = lirOperandFor(argument, ordinaryCarriers[i]);
    if (argumentOperand == zc::none) { return zc::none; }
    extraArguments.add(zc::mv(ZC_REQUIRE_NONNULL(argumentOperand)));
  }
  const auto& returnValue = continuation->terminator.returnValue().value;
  if (returnValue == zc::none) { return zc::none; }
  ZC_IF_SOME(value, returnValue) {
    if (value.kind() == mir::MirOperandKind::Constant ||
        value.place().local() != resultTemporary.id || value.place().projections().size() != 0) {
      return zc::none;
    }
  }

  auto callerEntryId = LirBlockId::fromOrdinal(1);
  auto callerContId = LirBlockId::fromOrdinal(2);
  auto calleeEntryId = LirBlockId::fromOrdinal(1);
  if (callerEntryId == zc::none || callerContId == zc::none || calleeEntryId == zc::none) {
    return zc::none;
  }

  zc::Vector<Function> functions;
  {
    zc::Vector<Statement> entryStatements;
    entryStatements.add(
        Statement::assign(ownerLocal.id.ordinal(), zc::mv(ZC_ASSERT_NONNULL(ownerConstant))));
    entryStatements.add(
        Statement::takeAddress(borrowTemporary.id.ordinal(), ownerLocal.id.ordinal()));
    zc::Vector<Operand> arguments;
    arguments.add(Operand::localUse(borrowTemporary.id.ordinal()));
    for (auto& extraArgument : extraArguments) { arguments.add(zc::mv(extraArgument)); }
    auto callTerminator = Terminator::callFunction(
        /*calleeIndex=*/1, resultTemporary.id.ordinal(), zc::mv(arguments),
        ZC_REQUIRE_NONNULL(callerContId));
    if (callTerminator == zc::none) { return zc::none; }
    zc::Vector<BasicBlock> callerBlocks;
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerEntryId), zc::mv(entryStatements),
                                ZC_REQUIRE_NONNULL(zc::mv(callTerminator))));
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerContId),
                                Terminator::returnLocal(resultTemporary.id.ordinal())));
    zc::Vector<Local> noParameters;
    zc::Vector<Local> locals;
    locals.add(Local(ownerLocal.id.ordinal(), ZC_REQUIRE_NONNULL(ownerCarrierValue)));
    locals.add(Local(borrowTemporary.id.ordinal(), receiverCarrierValue));
    locals.add(Local(resultTemporary.id.ordinal(), callerCarrierValue));
    // The zero-parameter entry folds to the reserved module-initializer symbol
    // the runtime `_start` invokes, so this receiver-call slice is runnable.
    functions.add(Function(caller.owner, zc::heapString("zom.module_init"), callerCarrierValue,
                           zc::mv(noParameters), zc::mv(locals), zc::mv(callerBlocks)));
  }
  {
    zc::Vector<Local> parameters;
    parameters.add(Local(receiverLocal.id.ordinal(), receiverCarrierValue));
    for (size_t i = 0; i < ordinaryCarriers.size(); ++i) {
      parameters.add(Local(receiverLocal.id.ordinal() + 1 + i, ordinaryCarriers[i]));
    }
    if (calleeFieldRead) {
      // The field read materializes in a synthesized result slot (the first body
      // local, ordinal receiver + 1): LoadField through the receiver pointer at
      // offset zero, then ReturnLocal the loaded field.
      const uint32_t resultOrdinal = receiverLocal.id.ordinal() + 1;
      zc::Vector<Statement> calleeStatements;
      calleeStatements.add(
          Statement::loadField(resultOrdinal, receiverLocal.id.ordinal(), /*fieldOffsetBytes=*/0));
      zc::Vector<BasicBlock> calleeBlocks;
      calleeBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(calleeEntryId), zc::mv(calleeStatements),
                                  Terminator::returnLocal(resultOrdinal)));
      zc::Vector<Local> calleeLocals;
      calleeLocals.add(Local(resultOrdinal, calleeCarrierValue));
      functions.add(Function(callee.owner, zc::heapString("zom.callee"), calleeCarrierValue,
                             zc::mv(parameters), zc::mv(calleeLocals), zc::mv(calleeBlocks)));
    } else if (calleeFieldWriteRead) {
      // Case D: StoreField the write constant through the mutable receiver
      // pointer at offset zero, then LoadField the same field into the
      // synthesized result slot (ordinal receiver + 1) and return it.
      const uint32_t resultOrdinal = receiverLocal.id.ordinal() + 1;
      zc::Vector<Statement> calleeStatements;
      calleeStatements.add(Statement::storeField(
          receiverLocal.id.ordinal(), Operand::constant(ZC_REQUIRE_NONNULL(calleeWriteConstant)),
          /*fieldOffsetBytes=*/0));
      calleeStatements.add(
          Statement::loadField(resultOrdinal, receiverLocal.id.ordinal(), /*fieldOffsetBytes=*/0));
      zc::Vector<BasicBlock> calleeBlocks;
      calleeBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(calleeEntryId), zc::mv(calleeStatements),
                                  Terminator::returnLocal(resultOrdinal)));
      zc::Vector<Local> calleeLocals;
      calleeLocals.add(Local(resultOrdinal, calleeCarrierValue));
      functions.add(Function(callee.owner, zc::heapString("zom.callee"), calleeCarrierValue,
                             zc::mv(parameters), zc::mv(calleeLocals), zc::mv(calleeBlocks)));
    } else if (calleeFieldArithmetic) {
      // Case G: LoadField the receiver field into the synthesized field slot,
      // combine it with the constant operand in an arithmetic statement into the
      // result slot, then return the result.
      zc::Vector<Statement> calleeStatements;
      calleeStatements.add(Statement::loadField(calleeFieldArithmeticFieldOrdinal,
                                                receiverLocal.id.ordinal(),
                                                /*fieldOffsetBytes=*/0));
      calleeStatements.add(Statement::arithmetic(
          calleeFieldArithmeticResultOrdinal, ZC_REQUIRE_NONNULL(calleeFieldArithmeticOp),
          zc::mv(ZC_REQUIRE_NONNULL(calleeFieldArithmeticLeft)),
          zc::mv(ZC_REQUIRE_NONNULL(calleeFieldArithmeticRight))));
      zc::Vector<BasicBlock> calleeBlocks;
      calleeBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(calleeEntryId), zc::mv(calleeStatements),
                                  Terminator::returnLocal(calleeFieldArithmeticResultOrdinal)));
      zc::Vector<Local> calleeLocals;
      calleeLocals.add(Local(calleeFieldArithmeticFieldOrdinal, calleeCarrierValue));
      calleeLocals.add(Local(calleeFieldArithmeticResultOrdinal, calleeCarrierValue));
      functions.add(Function(callee.owner, zc::heapString("zom.callee"), calleeCarrierValue,
                             zc::mv(parameters), zc::mv(calleeLocals), zc::mv(calleeBlocks)));
    } else if (calleeArithmetic) {
      // Case F: compute the arithmetic result over the ordinary parameter and a
      // literal/parameter operand, then return the result local.
      zc::Vector<Statement> calleeStatements;
      calleeStatements.add(Statement::arithmetic(
          calleeArithmeticResultOrdinal, ZC_REQUIRE_NONNULL(calleeArithmeticOp),
          zc::mv(ZC_REQUIRE_NONNULL(calleeArithmeticLeft)),
          zc::mv(ZC_REQUIRE_NONNULL(calleeArithmeticRight))));
      zc::Vector<BasicBlock> calleeBlocks;
      calleeBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(calleeEntryId), zc::mv(calleeStatements),
                                  Terminator::returnLocal(calleeArithmeticResultOrdinal)));
      zc::Vector<Local> calleeLocals;
      calleeLocals.add(Local(calleeArithmeticResultOrdinal, calleeCarrierValue));
      functions.add(Function(callee.owner, zc::heapString("zom.callee"), calleeCarrierValue,
                             zc::mv(parameters), zc::mv(calleeLocals), zc::mv(calleeBlocks)));
    } else if (calleeConstant != zc::none) {
      zc::Vector<BasicBlock> calleeBlocks;
      calleeBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(calleeEntryId),
                                  Terminator::returnInteger(ZC_REQUIRE_NONNULL(calleeConstant))));
      zc::Vector<Local> noLocals;
      functions.add(Function(callee.owner, zc::heapString("zom.callee"), calleeCarrierValue,
                             zc::mv(parameters), zc::mv(noLocals), zc::mv(calleeBlocks)));
    } else {
      // The method returns one of its ordinary parameters: the incoming
      // argument slot is returned directly with no body local.
      zc::Vector<BasicBlock> calleeBlocks;
      calleeBlocks.add(
          BasicBlock(ZC_REQUIRE_NONNULL(calleeEntryId),
                     Terminator::returnLocal(ZC_REQUIRE_NONNULL(calleeReturnParameterOrdinal))));
      zc::Vector<Local> noLocals;
      functions.add(Function(callee.owner, zc::heapString("zom.callee"), calleeCarrierValue,
                             zc::mv(parameters), zc::mv(noLocals), zc::mv(calleeBlocks)));
    }
  }

  return Module(zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerReceiverCallModuleWithLeaf(
    const mir::MirFunction& caller, const mir::MirFunction& callee, const mir::MirFunction& leaf,
    const type::SemanticTypeStore& semanticTypes) {
  // Callee and leaf share the constant-return method shape (shape A of
  // lowerReceiverCallModule): one receiver-parameter local, one block with no
  // statements, and a scalar constant return. The callee is the caller's call
  // target; the leaf is referenced by no call and is emitted alongside.
  zc::Maybe<IntegerConstant> calleeConstant;
  zc::Maybe<ValueType> calleeReceiverCarrier;
  zc::Maybe<ValueType> calleeResultCarrier;
  bool calleeIsMutable = false;
  zc::Maybe<IntegerConstant> leafConstant;
  zc::Maybe<ValueType> leafReceiverCarrier;
  zc::Maybe<ValueType> leafResultCarrier;
  bool leafIsMutable = false;
  auto validateConstantReturnMethod =
      [&](const mir::MirFunction& method, zc::Maybe<IntegerConstant>& constant,
          zc::Maybe<ValueType>& receiverCarrier, zc::Maybe<ValueType>& resultCarrier,
          bool& isMutable) -> bool {
    if (method.kind != mir::MirFunctionKind::Function ||
        method.sourceDefinitionKind != identity::DefinitionKind::Method ||
        method.locals.size() != 1 || method.blocks.size() != 1) {
      return false;
    }
    const auto& receiverLocal = method.locals[0];
    if (receiverLocal.kind != mir::MirLocalKind::Parameter) { return false; }
    auto mutableFlag = receiverReferenceIsMutable(receiverLocal.type, semanticTypes);
    if (mutableFlag == zc::none) { return false; }
    isMutable = ZC_ASSERT_NONNULL(mutableFlag);
    auto pointerCarrier = receiverPointerCarrier(receiverLocal.type, semanticTypes);
    if (pointerCarrier == zc::none) { return false; }
    receiverCarrier = ZC_REQUIRE_NONNULL(pointerCarrier);
    auto carrier = integerCarrierFor(method.resultType, semanticTypes);
    if (carrier == zc::none) { return false; }
    resultCarrier = ZC_REQUIRE_NONNULL(carrier);
    const auto& block = method.blocks[0];
    if (block.statements.size() != 0 || block.terminator.kind() != mir::MirTerminatorKind::Return) {
      return false;
    }
    const auto& returnValue = block.terminator.returnValue().value;
    if (returnValue == zc::none) { return false; }
    bool ok = false;
    ZC_IF_SOME(value, returnValue) {
      if (value.kind() == mir::MirOperandKind::Constant &&
          value.constantValue().type == method.resultType) {
        const auto integer = value.constantValue().value.integerValue();
        if (integer != zc::none) {
          auto bits = zeroExtendedBits(ZC_REQUIRE_NONNULL(integer),
                                       ZC_REQUIRE_NONNULL(resultCarrier).integerWidth());
          if (bits != zc::none) {
            constant =
                IntegerConstant::from(ZC_REQUIRE_NONNULL(resultCarrier), ZC_REQUIRE_NONNULL(bits));
            ok = true;
          }
        }
      }
    }
    return ok;
  };
  if (!validateConstantReturnMethod(callee, calleeConstant, calleeReceiverCarrier,
                                    calleeResultCarrier, calleeIsMutable) ||
      !validateConstantReturnMethod(leaf, leafConstant, leafReceiverCarrier, leafResultCarrier,
                                    leafIsMutable)) {
    return zc::none;
  }

  // Caller: one aggregate-initialized owner local, one receiver borrow
  // temporary whose mutability matches the callee receiver, and one call
  // result temporary; two blocks (Call then Return). This is the same caller
  // shape lowerReceiverCallModule admits, with the callee restricted to the
  // constant-return method shape above.
  if (caller.kind != mir::MirFunctionKind::Function ||
      caller.sourceDefinitionKind != identity::DefinitionKind::Function ||
      caller.locals.size() != 3 || caller.blocks.size() != 2 ||
      caller.resultType != callee.resultType) {
    return zc::none;
  }
  const auto& ownerLocal = caller.locals[0];
  const auto& borrowTemporary = caller.locals[1];
  const auto& resultTemporary = caller.locals[2];
  if (ownerLocal.kind != mir::MirLocalKind::UserLocal ||
      borrowTemporary.kind != mir::MirLocalKind::Temporary ||
      resultTemporary.kind != mir::MirLocalKind::Temporary) {
    return zc::none;
  }
  auto callerBorrowMutable = receiverReferenceIsMutable(borrowTemporary.type, semanticTypes);
  if (callerBorrowMutable == zc::none) { return zc::none; }
  const bool callerIsMutable = ZC_ASSERT_NONNULL(callerBorrowMutable);
  if (callerIsMutable != calleeIsMutable) { return zc::none; }
  auto callerCarrier = integerCarrierFor(caller.resultType, semanticTypes);
  if (callerCarrier == zc::none) { return zc::none; }
  const auto callerCarrierValue = ZC_REQUIRE_NONNULL(callerCarrier);

  const auto& entry = caller.blocks[0];
  const auto* continuation = mir::findCallContinuation(caller, entry);
  if (continuation == nullptr) { return zc::none; }
  if (entry.statements.size() != 5 || entry.terminator.kind() != mir::MirTerminatorKind::Call ||
      continuation->statements.size() != 0 ||
      continuation->terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  if (entry.statements[0].kind() != mir::MirStatementKind::StorageLive ||
      entry.statements[0].storageLocal() != ownerLocal.id ||
      entry.statements[1].kind() != mir::MirStatementKind::Assign ||
      entry.statements[2].kind() != mir::MirStatementKind::StorageLive ||
      entry.statements[2].storageLocal() != borrowTemporary.id ||
      entry.statements[3].kind() != mir::MirStatementKind::BorrowCreation ||
      entry.statements[4].kind() != mir::MirStatementKind::StorageLive ||
      entry.statements[4].storageLocal() != resultTemporary.id) {
    return zc::none;
  }
  // The owner initializer is a one-element nominal aggregate of a scalar
  // constant (the struct literal). Its value folds into the owner slot.
  const auto& initialization = entry.statements[1].assignmentValue();
  if (initialization.initialization != mir::MirInitializationKind::Initialize ||
      initialization.destination.local() != ownerLocal.id ||
      initialization.destination.projections().size() != 0 ||
      initialization.value.kind() != mir::MirRvalueKind::NominalAggregate) {
    return zc::none;
  }
  const auto& aggregate = initialization.value.nominalAggregateValue();
  if (aggregate.type != ownerLocal.type || aggregate.elements.size() != 1) { return zc::none; }
  const auto& elementOperand = aggregate.elements[0].operand;
  if (elementOperand.kind() != mir::MirOperandKind::Constant) { return zc::none; }
  auto ownerCarrier = integerCarrierFor(elementOperand.constantValue().type, semanticTypes);
  if (ownerCarrier == zc::none) { return zc::none; }
  const auto ownerCarrierValue = ZC_REQUIRE_NONNULL(ownerCarrier);
  auto ownerConstant = lirOperandFor(elementOperand, ownerCarrierValue);
  if (ownerConstant == zc::none) { return zc::none; }

  const auto& borrow = entry.statements[3].borrowCreationValue();
  const auto expectedBorrowKind =
      callerIsMutable ? mir::MirBorrowKind::Mutable : mir::MirBorrowKind::Shared;
  if (borrow.kind != expectedBorrowKind || borrow.destination.local() != borrowTemporary.id ||
      borrow.destination.projections().size() != 0 || borrow.source.local() != ownerLocal.id ||
      borrow.source.projections().size() != 0) {
    return zc::none;
  }

  const auto& mirCall = entry.terminator.callValue();
  const auto expectedEffectKind = callerIsMutable ? mir::MirCallEffectKind::ActivateMutableReceiver
                                                  : mir::MirCallEffectKind::NoActivation;
  if (!mirCall.callee.isSourceFor(callee.owner) || mirCall.arguments.size() != 1 ||
      mirCall.effect.kind() != expectedEffectKind ||
      mirCall.destination.local() != resultTemporary.id ||
      mirCall.destination.projections().size() != 0 || mirCall.normalTarget != continuation->id ||
      mirCall.unwindTarget != zc::none) {
    return zc::none;
  }
  if (callerIsMutable) {
    auto activated = mirCall.effect.activatedMutableReceiver();
    if (activated == zc::none || ZC_ASSERT_NONNULL(activated) != borrowTemporary.id) {
      return zc::none;
    }
  }
  const auto& receiverArgument = mirCall.arguments[0];
  if (receiverArgument.kind() == mir::MirOperandKind::Constant ||
      receiverArgument.place().local() != borrowTemporary.id ||
      receiverArgument.place().projections().size() != 0) {
    return zc::none;
  }
  const auto& returnValue = continuation->terminator.returnValue().value;
  if (returnValue == zc::none) { return zc::none; }
  ZC_IF_SOME(value, returnValue) {
    if (value.kind() == mir::MirOperandKind::Constant ||
        value.place().local() != resultTemporary.id || value.place().projections().size() != 0) {
      return zc::none;
    }
  }

  auto callerEntryId = LirBlockId::fromOrdinal(1);
  auto callerContId = LirBlockId::fromOrdinal(2);
  auto calleeEntryId = LirBlockId::fromOrdinal(1);
  auto leafEntryId = LirBlockId::fromOrdinal(1);
  if (callerEntryId == zc::none || callerContId == zc::none || calleeEntryId == zc::none ||
      leafEntryId == zc::none) {
    return zc::none;
  }

  zc::Vector<Function> functions;

  // Function 0: the caller. Its call targets function index 1 (the callee) in
  // the fixed emission order below; the leaf at index 2 is never referenced.
  {
    zc::Vector<Statement> entryStatements;
    entryStatements.add(
        Statement::assign(ownerLocal.id.ordinal(), zc::mv(ZC_REQUIRE_NONNULL(ownerConstant))));
    entryStatements.add(
        Statement::takeAddress(borrowTemporary.id.ordinal(), ownerLocal.id.ordinal()));
    zc::Vector<Operand> arguments;
    arguments.add(Operand::localUse(borrowTemporary.id.ordinal()));
    auto callTerminator = Terminator::callFunction(
        /*calleeIndex=*/1, resultTemporary.id.ordinal(), zc::mv(arguments),
        ZC_REQUIRE_NONNULL(callerContId));
    if (callTerminator == zc::none) { return zc::none; }
    zc::Vector<BasicBlock> callerBlocks;
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerEntryId), zc::mv(entryStatements),
                                ZC_REQUIRE_NONNULL(zc::mv(callTerminator))));
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerContId),
                                Terminator::returnLocal(resultTemporary.id.ordinal())));
    zc::Vector<Local> noParameters;
    zc::Vector<Local> locals;
    locals.add(Local(ownerLocal.id.ordinal(), ownerCarrierValue));
    locals.add(Local(borrowTemporary.id.ordinal(), ZC_REQUIRE_NONNULL(calleeReceiverCarrier)));
    locals.add(Local(resultTemporary.id.ordinal(), callerCarrierValue));
    functions.add(Function(caller.owner, zc::heapString("zom.module_init"), callerCarrierValue,
                           zc::mv(noParameters), zc::mv(locals), zc::mv(callerBlocks)));
  }

  // Function 1: the callee, a single block returning its integer constant.
  {
    zc::Vector<BasicBlock> calleeBlocks;
    calleeBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(calleeEntryId),
                                Terminator::returnInteger(ZC_REQUIRE_NONNULL(calleeConstant))));
    zc::Vector<Local> parameters;
    parameters.add(Local(callee.locals[0].id.ordinal(), ZC_REQUIRE_NONNULL(calleeReceiverCarrier)));
    zc::Vector<Local> noLocals;
    functions.add(Function(callee.owner, zc::heapString("zom.callee"),
                           ZC_REQUIRE_NONNULL(calleeResultCarrier), zc::mv(parameters),
                           zc::mv(noLocals), zc::mv(calleeBlocks)));
  }

  // Function 2: the standalone leaf, a single block returning its integer
  // constant. It calls nothing and is called by nothing.
  {
    zc::Vector<BasicBlock> leafBlocks;
    leafBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(leafEntryId),
                              Terminator::returnInteger(ZC_REQUIRE_NONNULL(leafConstant))));
    zc::Vector<Local> parameters;
    parameters.add(Local(leaf.locals[0].id.ordinal(), ZC_REQUIRE_NONNULL(leafReceiverCarrier)));
    zc::Vector<Local> noLocals;
    functions.add(Function(leaf.owner, zc::heapString("zom.leaf"),
                           ZC_REQUIRE_NONNULL(leafResultCarrier), zc::mv(parameters),
                           zc::mv(noLocals), zc::mv(leafBlocks)));
  }

  return Module(zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerReceiverConditionalCallModule(
    const mir::MirFunction& caller, const mir::MirFunction& callee,
    const type::SemanticTypeStore& semanticTypes) {
  // Callee: a shared-receiver method with one bool ordinary parameter and a
  // four-block literal-arm conditional. Locals are the receiver pointer at
  // ordinal 1, the bool parameter at ordinal 2, and the FunctionResult at
  // ordinal 3.
  if (callee.kind != mir::MirFunctionKind::Function ||
      callee.sourceDefinitionKind != identity::DefinitionKind::Method) {
    return zc::none;
  }
  const auto& receiverLocal = callee.locals[0];
  const auto& conditionLocal = callee.locals[1];
  const auto& resultLocal = callee.locals[2];
  if (receiverLocal.kind != mir::MirLocalKind::Parameter ||
      conditionLocal.kind != mir::MirLocalKind::Parameter ||
      resultLocal.kind != mir::MirLocalKind::FunctionResult) {
    return zc::none;
  }
  auto calleeReceiverMutable = receiverReferenceIsMutable(receiverLocal.type, semanticTypes);
  if (calleeReceiverMutable == zc::none || ZC_ASSERT_NONNULL(calleeReceiverMutable)) {
    return zc::none;
  }
  auto receiverCarrier = receiverPointerCarrier(receiverLocal.type, semanticTypes);
  const auto receiverCarrierValue = ZC_REQUIRE_NONNULL(receiverCarrier);
  auto conditionCarrier = boolCarrierFor(conditionLocal.type, semanticTypes);
  const auto conditionCarrierValue = ZC_REQUIRE_NONNULL(conditionCarrier);
  auto calleeCarrier = integerCarrierFor(callee.resultType, semanticTypes);
  const auto calleeCarrierValue = ZC_REQUIRE_NONNULL(calleeCarrier);

  const auto& entry = callee.blocks[0];
  const mir::MirBasicBlock* thenBlock = nullptr;
  const mir::MirBasicBlock* elseBlock = nullptr;
  const mir::MirBasicBlock* joinBlock = nullptr;
  if (!mir::resolveDiamondCfg(callee, thenBlock, elseBlock, joinBlock)) { return zc::none; }
  if (entry.statements.size() != 1 ||
      entry.statements[0].kind() != mir::MirStatementKind::StorageLive ||
      entry.statements[0].storageLocal() != resultLocal.id ||
      entry.terminator.kind() != mir::MirTerminatorKind::SwitchInt ||
      thenBlock->statements.size() != 1 ||
      thenBlock->statements[0].kind() != mir::MirStatementKind::Assign ||
      thenBlock->terminator.kind() != mir::MirTerminatorKind::Goto ||
      elseBlock->statements.size() != 1 ||
      elseBlock->statements[0].kind() != mir::MirStatementKind::Assign ||
      elseBlock->terminator.kind() != mir::MirTerminatorKind::Goto ||
      joinBlock->statements.size() != 0 ||
      joinBlock->terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& switchInt = entry.terminator.switchIntValue();
  if (switchInt.discriminant.kind() != mir::MirOperandKind::Copy ||
      switchInt.discriminant.place().local() != conditionLocal.id ||
      switchInt.discriminant.place().projections().size() != 0 || switchInt.arms.size() != 2 ||
      switchInt.defaultTarget != elseBlock->id) {
    return zc::none;
  }
  auto trueLiteral = switchInt.arms[0].value.booleanValue();
  auto falseLiteral = switchInt.arms[1].value.booleanValue();
  if (trueLiteral == zc::none || falseLiteral == zc::none || !ZC_ASSERT_NONNULL(trueLiteral) ||
      ZC_ASSERT_NONNULL(falseLiteral) || switchInt.arms[0].target != thenBlock->id ||
      switchInt.arms[1].target != elseBlock->id) {
    return zc::none;
  }
  if (thenBlock->terminator.gotoValue().target != joinBlock->id ||
      elseBlock->terminator.gotoValue().target != joinBlock->id) {
    return zc::none;
  }
  auto armConstant = [&](const mir::MirBasicBlock& branch) -> zc::Maybe<IntegerConstant> {
    const auto& assignment = branch.statements[0].assignmentValue();
    if (assignment.initialization != mir::MirInitializationKind::Initialize ||
        assignment.destination.local() != resultLocal.id ||
        assignment.destination.projections().size() != 0 ||
        assignment.value.kind() != mir::MirRvalueKind::Use ||
        assignment.value.useValue().operand.kind() != mir::MirOperandKind::Constant) {
      return zc::none;
    }
    const auto& constantOperand = assignment.value.useValue().operand.constantValue();
    const auto integer = constantOperand.value.integerValue();
    if (integer == zc::none) { return zc::none; }
    auto bits = zeroExtendedBits(ZC_REQUIRE_NONNULL(integer), calleeCarrierValue.integerWidth());
    if (bits == zc::none) { return zc::none; }
    return IntegerConstant::from(calleeCarrierValue, ZC_REQUIRE_NONNULL(bits));
  };
  auto thenConstant = armConstant(*thenBlock);
  auto elseConstant = armConstant(*elseBlock);
  const auto& joinReturn = joinBlock->terminator.returnValue().value;
  if (thenConstant == zc::none || elseConstant == zc::none || joinReturn == zc::none) {
    return zc::none;
  }
  ZC_IF_SOME(value, joinReturn) {
    if (value.kind() == mir::MirOperandKind::Constant || value.place().local() != resultLocal.id ||
        value.place().projections().size() != 0) {
      return zc::none;
    }
  }

  // Caller: one aggregate-initialized owner local, one shared-receiver borrow
  // temporary, and one result temporary, with one constant bool argument.
  // A comparison-argument variant adds one bool temporary and two statements
  // (StorageLive + Comparison assign) for a field comparison on the owner.
  const bool hasComparisonArgument = (caller.locals.size() == 4);
  if (caller.kind != mir::MirFunctionKind::Function ||
      caller.sourceDefinitionKind != identity::DefinitionKind::Function ||
      (caller.locals.size() != 3 && caller.locals.size() != 4) || caller.blocks.size() != 2 ||
      caller.resultType != callee.resultType) {
    return zc::none;
  }
  const auto& ownerLocal = caller.locals[0];
  const auto& borrowTemporary = caller.locals[1];
  const auto& resultTemporary = hasComparisonArgument ? caller.locals[3] : caller.locals[2];
  if (ownerLocal.kind != mir::MirLocalKind::UserLocal ||
      borrowTemporary.kind != mir::MirLocalKind::Temporary ||
      resultTemporary.kind != mir::MirLocalKind::Temporary) {
    return zc::none;
  }
  const mir::MirLocalDeclaration* comparisonTemporary = nullptr;
  if (hasComparisonArgument) {
    comparisonTemporary = &caller.locals[2];
    if (comparisonTemporary->kind != mir::MirLocalKind::Temporary) { return zc::none; }
  }
  auto callerBorrowMutable = receiverReferenceIsMutable(borrowTemporary.type, semanticTypes);
  if (callerBorrowMutable == zc::none || ZC_ASSERT_NONNULL(callerBorrowMutable)) {
    return zc::none;
  }
  auto callerCarrier = integerCarrierFor(caller.resultType, semanticTypes);
  const auto callerCarrierValue = ZC_REQUIRE_NONNULL(callerCarrier);

  const auto& callerEntry = caller.blocks[0];
  const auto* callerContinuation = mir::findCallContinuation(caller, callerEntry);
  if (callerContinuation == nullptr) { return zc::none; }
  const size_t expectedStatements = hasComparisonArgument ? 7 : 5;
  if (callerEntry.statements.size() != expectedStatements ||
      callerEntry.terminator.kind() != mir::MirTerminatorKind::Call ||
      callerContinuation->statements.size() != 0 ||
      callerContinuation->terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  if (callerEntry.statements[0].kind() != mir::MirStatementKind::StorageLive ||
      callerEntry.statements[0].storageLocal() != ownerLocal.id ||
      callerEntry.statements[1].kind() != mir::MirStatementKind::Assign ||
      callerEntry.statements[2].kind() != mir::MirStatementKind::StorageLive ||
      callerEntry.statements[2].storageLocal() != borrowTemporary.id ||
      callerEntry.statements[3].kind() != mir::MirStatementKind::BorrowCreation) {
    return zc::none;
  }
  if (hasComparisonArgument) {
    if (callerEntry.statements[4].kind() != mir::MirStatementKind::StorageLive ||
        callerEntry.statements[4].storageLocal() != comparisonTemporary->id ||
        callerEntry.statements[5].kind() != mir::MirStatementKind::Assign ||
        callerEntry.statements[6].kind() != mir::MirStatementKind::StorageLive ||
        callerEntry.statements[6].storageLocal() != resultTemporary.id) {
      return zc::none;
    }
  } else {
    if (callerEntry.statements[4].kind() != mir::MirStatementKind::StorageLive ||
        callerEntry.statements[4].storageLocal() != resultTemporary.id) {
      return zc::none;
    }
  }
  const auto& initialization = callerEntry.statements[1].assignmentValue();
  if (initialization.initialization != mir::MirInitializationKind::Initialize ||
      initialization.destination.local() != ownerLocal.id ||
      initialization.destination.projections().size() != 0 ||
      initialization.value.kind() != mir::MirRvalueKind::NominalAggregate) {
    return zc::none;
  }
  const auto& aggregate = initialization.value.nominalAggregateValue();
  if (aggregate.type != ownerLocal.type || aggregate.elements.size() != 1) { return zc::none; }
  const auto& elementOperand = aggregate.elements[0].operand;
  if (elementOperand.kind() != mir::MirOperandKind::Constant) { return zc::none; }
  auto ownerCarrier = integerCarrierFor(elementOperand.constantValue().type, semanticTypes);
  if (ownerCarrier == zc::none) { return zc::none; }
  const auto ownerCarrierValue = ZC_REQUIRE_NONNULL(ownerCarrier);
  auto ownerConstant = lirOperandFor(elementOperand, ownerCarrierValue);
  if (ownerConstant == zc::none) { return zc::none; }

  const auto& borrow = callerEntry.statements[3].borrowCreationValue();
  if (borrow.kind != mir::MirBorrowKind::Shared ||
      borrow.destination.local() != borrowTemporary.id ||
      borrow.destination.projections().size() != 0 || borrow.source.local() != ownerLocal.id ||
      borrow.source.projections().size() != 0) {
    return zc::none;
  }

  // For the comparison-argument shape, validate the field-comparison
  // assignment: the destination is the bool temporary, the left operand is a
  // field projection on the owner, and the right is a constant.
  zc::Maybe<ComparisonOp> comparisonOp;
  zc::Maybe<Operand> comparisonLiteralOperand;
  if (hasComparisonArgument) {
    const auto& comparisonAssign = callerEntry.statements[5].assignmentValue();
    if (comparisonAssign.initialization != mir::MirInitializationKind::Initialize ||
        comparisonAssign.destination.local() != comparisonTemporary->id ||
        comparisonAssign.destination.projections().size() != 0 ||
        comparisonAssign.value.kind() != mir::MirRvalueKind::Comparison) {
      return zc::none;
    }
    const auto& comparison = comparisonAssign.value.comparisonValue();
    comparisonOp = lirComparisonOpFor(comparison, semanticTypes);
    if (comparisonOp == zc::none) { return zc::none; }
    if (comparison.left.kind() == mir::MirOperandKind::Constant ||
        comparison.left.place().local() != ownerLocal.id ||
        comparison.left.place().projections().size() != 1) {
      return zc::none;
    }
    if (comparison.right.kind() != mir::MirOperandKind::Constant) { return zc::none; }
    // The literal operand shares the owner field's carrier (the aggregate's
    // single element type), not the comparison result type.
    comparisonLiteralOperand = lirOperandFor(comparison.right, ownerCarrierValue);
    if (comparisonLiteralOperand == zc::none) { return zc::none; }
  }

  const auto& mirCall = callerEntry.terminator.callValue();
  if (!mirCall.callee.isSourceFor(callee.owner) || mirCall.arguments.size() != 2 ||
      mirCall.effect.kind() != mir::MirCallEffectKind::NoActivation ||
      mirCall.destination.local() != resultTemporary.id ||
      mirCall.destination.projections().size() != 0 ||
      mirCall.normalTarget != callerContinuation->id || mirCall.unwindTarget != zc::none) {
    return zc::none;
  }
  const auto& receiverArgument = mirCall.arguments[0];
  if (receiverArgument.kind() == mir::MirOperandKind::Constant ||
      receiverArgument.place().local() != borrowTemporary.id ||
      receiverArgument.place().projections().size() != 0) {
    return zc::none;
  }
  const auto& boolArgument = mirCall.arguments[1];
  zc::Maybe<Operand> boolArgumentOperand;
  if (hasComparisonArgument) {
    // The bool argument is a place-use of the comparison temporary.
    if (boolArgument.kind() == mir::MirOperandKind::Constant ||
        boolArgument.place().local() != comparisonTemporary->id ||
        boolArgument.place().projections().size() != 0) {
      return zc::none;
    }
    boolArgumentOperand = Operand::localUse(comparisonTemporary->id.ordinal());
  } else {
    // A bool argument carries an i1 constant distinct from the integer path.
    if (boolArgument.kind() != mir::MirOperandKind::Constant ||
        boolArgument.constantValue().type != conditionLocal.type) {
      return zc::none;
    }
    const auto boolConstant = boolArgument.constantValue().value.booleanValue();
    if (boolConstant == zc::none) { return zc::none; }
    auto boolIntegerConstant =
        IntegerConstant::from(conditionCarrierValue, ZC_ASSERT_NONNULL(boolConstant) ? 1 : 0);
    if (boolIntegerConstant == zc::none) { return zc::none; }
    boolArgumentOperand = Operand::constant(ZC_ASSERT_NONNULL(boolIntegerConstant));
  }
  const auto& callerReturn = callerContinuation->terminator.returnValue().value;
  ZC_IF_SOME(value, callerReturn) {
    if (value.kind() == mir::MirOperandKind::Constant ||
        value.place().local() != resultTemporary.id || value.place().projections().size() != 0) {
      return zc::none;
    }
  }

  auto callerEntryId = LirBlockId::fromOrdinal(1);
  auto callerContId = LirBlockId::fromOrdinal(2);
  auto calleeEntryId = LirBlockId::fromOrdinal(1);
  auto calleeThenId = LirBlockId::fromOrdinal(2);
  auto calleeElseId = LirBlockId::fromOrdinal(3);
  auto calleeJoinId = LirBlockId::fromOrdinal(4);
  if (callerEntryId == zc::none || callerContId == zc::none || calleeEntryId == zc::none ||
      calleeThenId == zc::none || calleeElseId == zc::none || calleeJoinId == zc::none) {
    return zc::none;
  }

  zc::Vector<Function> functions;
  {
    zc::Vector<Statement> entryStatements;
    entryStatements.add(
        Statement::assign(ownerLocal.id.ordinal(), zc::mv(ZC_ASSERT_NONNULL(ownerConstant))));
    entryStatements.add(
        Statement::takeAddress(borrowTemporary.id.ordinal(), ownerLocal.id.ordinal()));
    if (hasComparisonArgument) {
      // The owner local in LIR is a scalar holding the single field value
      // directly, so the field comparison is Compare(owner, literal).
      entryStatements.add(Statement::compare(comparisonTemporary->id.ordinal(),
                                             ZC_REQUIRE_NONNULL(comparisonOp),
                                             Operand::localUse(ownerLocal.id.ordinal()),
                                             zc::mv(ZC_REQUIRE_NONNULL(comparisonLiteralOperand))));
    }
    zc::Vector<Operand> arguments;
    arguments.add(Operand::localUse(borrowTemporary.id.ordinal()));
    arguments.add(zc::mv(ZC_REQUIRE_NONNULL(boolArgumentOperand)));
    auto callTerminator = Terminator::callFunction(
        /*calleeIndex=*/1, resultTemporary.id.ordinal(), zc::mv(arguments),
        ZC_REQUIRE_NONNULL(callerContId));
    if (callTerminator == zc::none) { return zc::none; }
    zc::Vector<BasicBlock> callerBlocks;
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerEntryId), zc::mv(entryStatements),
                                ZC_REQUIRE_NONNULL(zc::mv(callTerminator))));
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerContId),
                                Terminator::returnLocal(resultTemporary.id.ordinal())));
    zc::Vector<Local> noParameters;
    zc::Vector<Local> locals;
    locals.add(Local(ownerLocal.id.ordinal(), ownerCarrierValue));
    locals.add(Local(borrowTemporary.id.ordinal(), receiverCarrierValue));
    if (hasComparisonArgument) {
      locals.add(Local(comparisonTemporary->id.ordinal(), conditionCarrierValue));
    }
    locals.add(Local(resultTemporary.id.ordinal(), callerCarrierValue));
    functions.add(Function(caller.owner, zc::heapString("zom.module_init"), callerCarrierValue,
                           zc::mv(noParameters), zc::mv(locals), zc::mv(callerBlocks)));
  }
  {
    zc::Vector<Local> parameters;
    parameters.add(Local(receiverLocal.id.ordinal(), receiverCarrierValue));
    parameters.add(Local(conditionLocal.id.ordinal(), conditionCarrierValue));
    zc::Vector<Local> locals;
    locals.add(Local(resultLocal.id.ordinal(), calleeCarrierValue));
    zc::Vector<BasicBlock> calleeBlocks;
    calleeBlocks.add(BasicBlock(
        ZC_REQUIRE_NONNULL(calleeEntryId),
        Terminator::condBranch(conditionLocal.id.ordinal(), ZC_REQUIRE_NONNULL(calleeThenId),
                               ZC_REQUIRE_NONNULL(calleeElseId))));
    zc::Vector<Statement> thenStatements;
    thenStatements.add(Statement::assign(resultLocal.id.ordinal(),
                                         Operand::constant(ZC_ASSERT_NONNULL(thenConstant))));
    calleeBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(calleeThenId), zc::mv(thenStatements),
                                Terminator::gotoBlock(ZC_REQUIRE_NONNULL(calleeJoinId))));
    zc::Vector<Statement> elseStatements;
    elseStatements.add(Statement::assign(resultLocal.id.ordinal(),
                                         Operand::constant(ZC_ASSERT_NONNULL(elseConstant))));
    calleeBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(calleeElseId), zc::mv(elseStatements),
                                Terminator::gotoBlock(ZC_REQUIRE_NONNULL(calleeJoinId))));
    zc::Vector<Statement> joinStatements;
    calleeBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(calleeJoinId), zc::mv(joinStatements),
                                Terminator::returnLocal(resultLocal.id.ordinal())));
    functions.add(Function(callee.owner, zc::heapString("zom.callee"), calleeCarrierValue,
                           zc::mv(parameters), zc::mv(locals), zc::mv(calleeBlocks)));
  }
  return Module(zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerReceiverSelfCallModule(
    const mir::MirFunction& caller, const mir::MirFunction& forwarder, const mir::MirFunction& leaf,
    const type::SemanticTypeStore& semanticTypes) {
  // Forwarder: a shared-receiver Method with one leading receiver Parameter and
  // one result Temporary; two blocks (StorageLive(result) + Call forwarding the
  // receiver local, then Return of the result).
  if (forwarder.kind != mir::MirFunctionKind::Function ||
      forwarder.sourceDefinitionKind != identity::DefinitionKind::Method ||
      forwarder.locals.size() != 2 || forwarder.blocks.size() != 2 ||
      forwarder.resultType != leaf.resultType) {
    return zc::none;
  }
  const auto& forwarderReceiver = forwarder.locals[0];
  const auto& forwarderResult = forwarder.locals[1];
  if (forwarderReceiver.kind != mir::MirLocalKind::Parameter ||
      forwarderResult.kind != mir::MirLocalKind::Temporary) {
    return zc::none;
  }
  auto forwarderReceiverMutable = receiverReferenceIsMutable(forwarderReceiver.type, semanticTypes);
  if (forwarderReceiverMutable == zc::none || ZC_ASSERT_NONNULL(forwarderReceiverMutable)) {
    return zc::none;
  }
  auto pointerCarrier = receiverPointerCarrier(forwarderReceiver.type, semanticTypes);
  if (pointerCarrier == zc::none) { return zc::none; }
  const auto pointerCarrierValue = ZC_REQUIRE_NONNULL(pointerCarrier);
  auto forwarderCarrier = integerCarrierFor(forwarder.resultType, semanticTypes);
  if (forwarderCarrier == zc::none) { return zc::none; }
  const auto forwarderCarrierValue = ZC_REQUIRE_NONNULL(forwarderCarrier);
  const uint32_t forwarderResultOrdinal = forwarderResult.id.ordinal();
  const uint32_t forwarderReceiverOrdinal = forwarderReceiver.id.ordinal();

  const auto& forwarderEntry = forwarder.blocks[0];
  const auto* forwarderCont = mir::findCallContinuation(forwarder, forwarderEntry);
  if (forwarderCont == nullptr) { return zc::none; }
  if (forwarderEntry.statements.size() != 1 ||
      forwarderEntry.statements[0].kind() != mir::MirStatementKind::StorageLive ||
      forwarderEntry.statements[0].storageLocal() != forwarderResult.id ||
      forwarderEntry.terminator.kind() != mir::MirTerminatorKind::Call) {
    return zc::none;
  }
  const auto& forwarderCall = forwarderEntry.terminator.callValue();
  if (!forwarderCall.callee.isSourceFor(leaf.owner) || forwarderCall.arguments.size() != 1 ||
      forwarderCall.effect.kind() != mir::MirCallEffectKind::NoActivation ||
      forwarderCall.destination.local() != forwarderResult.id ||
      forwarderCall.destination.projections().size() != 0 ||
      forwarderCall.normalTarget != forwarderCont->id || forwarderCall.unwindTarget != zc::none) {
    return zc::none;
  }
  const auto& forwardedReceiver = forwarderCall.arguments[0];
  if (forwardedReceiver.kind() == mir::MirOperandKind::Constant ||
      forwardedReceiver.place().local() != forwarderReceiver.id ||
      forwardedReceiver.place().projections().size() != 0) {
    return zc::none;
  }
  if (forwarderCont->statements.size() != 0 ||
      forwarderCont->terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& forwarderReturn = forwarderCont->terminator.returnValue().value;
  if (forwarderReturn == zc::none) { return zc::none; }
  bool returnsResult = false;
  ZC_IF_SOME(value, forwarderReturn) {
    returnsResult = value.kind() != mir::MirOperandKind::Constant &&
                    value.place().local() == forwarderResult.id &&
                    value.place().projections().size() == 0;
  }
  if (!returnsResult) { return zc::none; }

  // Leaf: a shared-receiver Method with one receiver Parameter and a single
  // block returning a scalar constant.
  if (leaf.kind != mir::MirFunctionKind::Function ||
      leaf.sourceDefinitionKind != identity::DefinitionKind::Method || leaf.locals.size() != 1 ||
      leaf.blocks.size() != 1) {
    return zc::none;
  }
  const auto& leafReceiver = leaf.locals[0];
  if (leafReceiver.kind != mir::MirLocalKind::Parameter) { return zc::none; }
  auto leafReceiverMutable = receiverReferenceIsMutable(leafReceiver.type, semanticTypes);
  if (leafReceiverMutable == zc::none || ZC_ASSERT_NONNULL(leafReceiverMutable)) {
    return zc::none;
  }
  if (leafReceiver.type != forwarderReceiver.type) { return zc::none; }
  auto leafCarrier = integerCarrierFor(leaf.resultType, semanticTypes);
  if (leafCarrier == zc::none) { return zc::none; }
  const auto leafCarrierValue = ZC_REQUIRE_NONNULL(leafCarrier);
  const auto& leafBlock = leaf.blocks[0];
  if (leafBlock.statements.size() != 0 ||
      leafBlock.terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& leafReturn = leafBlock.terminator.returnValue().value;
  if (leafReturn == zc::none) { return zc::none; }
  zc::Maybe<IntegerConstant> leafConstant;
  ZC_IF_SOME(value, leafReturn) {
    if (value.kind() != mir::MirOperandKind::Constant ||
        value.constantValue().type != leaf.resultType) {
      return zc::none;
    }
    const auto integer = value.constantValue().value.integerValue();
    if (integer == zc::none) { return zc::none; }
    auto bits = zeroExtendedBits(ZC_REQUIRE_NONNULL(integer), leafCarrierValue.integerWidth());
    if (bits == zc::none) { return zc::none; }
    leafConstant = IntegerConstant::from(leafCarrierValue, ZC_REQUIRE_NONNULL(bits));
  }
  if (leafConstant == zc::none) { return zc::none; }

  // Caller: the existing two-function receiver-call caller shape: one owner
  // UserLocal, one borrow Temporary, one result Temporary; five entry
  // statements initializing the one-field owner, taking its address, and
  // StorageLive(result), then a Call whose receiver argument is the borrow
  // temporary and whose target is the forwarder.
  if (caller.kind != mir::MirFunctionKind::Function ||
      caller.sourceDefinitionKind != identity::DefinitionKind::Function ||
      caller.locals.size() != 3 || caller.blocks.size() != 2 ||
      caller.resultType != leaf.resultType) {
    return zc::none;
  }
  const auto& ownerLocal = caller.locals[0];
  const auto& borrowTemporary = caller.locals[1];
  const auto& resultTemporary = caller.locals[2];
  if (ownerLocal.kind != mir::MirLocalKind::UserLocal ||
      borrowTemporary.kind != mir::MirLocalKind::Temporary ||
      resultTemporary.kind != mir::MirLocalKind::Temporary) {
    return zc::none;
  }
  auto callerBorrowMutable = receiverReferenceIsMutable(borrowTemporary.type, semanticTypes);
  if (callerBorrowMutable == zc::none || ZC_ASSERT_NONNULL(callerBorrowMutable)) {
    return zc::none;
  }
  auto callerCarrier = integerCarrierFor(caller.resultType, semanticTypes);
  if (callerCarrier == zc::none) { return zc::none; }
  const auto callerCarrierValue = ZC_REQUIRE_NONNULL(callerCarrier);
  const auto& callerEntry = caller.blocks[0];
  const auto* callerCont = mir::findCallContinuation(caller, callerEntry);
  if (callerCont == nullptr) { return zc::none; }
  if (callerEntry.statements.size() != 5 ||
      callerEntry.terminator.kind() != mir::MirTerminatorKind::Call ||
      callerCont->statements.size() != 0 ||
      callerCont->terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  if (callerEntry.statements[0].kind() != mir::MirStatementKind::StorageLive ||
      callerEntry.statements[0].storageLocal() != ownerLocal.id ||
      callerEntry.statements[1].kind() != mir::MirStatementKind::Assign ||
      callerEntry.statements[2].kind() != mir::MirStatementKind::StorageLive ||
      callerEntry.statements[2].storageLocal() != borrowTemporary.id ||
      callerEntry.statements[3].kind() != mir::MirStatementKind::BorrowCreation ||
      callerEntry.statements[4].kind() != mir::MirStatementKind::StorageLive ||
      callerEntry.statements[4].storageLocal() != resultTemporary.id) {
    return zc::none;
  }
  const auto& initialization = callerEntry.statements[1].assignmentValue();
  if (initialization.initialization != mir::MirInitializationKind::Initialize ||
      initialization.destination.local() != ownerLocal.id ||
      initialization.destination.projections().size() != 0 ||
      initialization.value.kind() != mir::MirRvalueKind::NominalAggregate) {
    return zc::none;
  }
  const auto& aggregate = initialization.value.nominalAggregateValue();
  if (aggregate.type != ownerLocal.type || aggregate.elements.size() != 1) { return zc::none; }
  const auto& elementOperand = aggregate.elements[0].operand;
  if (elementOperand.kind() != mir::MirOperandKind::Constant) { return zc::none; }
  auto ownerCarrier = integerCarrierFor(elementOperand.constantValue().type, semanticTypes);
  if (ownerCarrier == zc::none) { return zc::none; }
  const auto ownerCarrierValue = ZC_REQUIRE_NONNULL(ownerCarrier);
  auto ownerConstant = lirOperandFor(elementOperand, ownerCarrierValue);
  if (ownerConstant == zc::none) { return zc::none; }
  const auto& borrow = callerEntry.statements[3].borrowCreationValue();
  if (borrow.kind != mir::MirBorrowKind::Shared ||
      borrow.destination.local() != borrowTemporary.id ||
      borrow.destination.projections().size() != 0 || borrow.source.local() != ownerLocal.id ||
      borrow.source.projections().size() != 0) {
    return zc::none;
  }
  const auto& callerCall = callerEntry.terminator.callValue();
  if (!callerCall.callee.isSourceFor(forwarder.owner) || callerCall.arguments.size() != 1 ||
      callerCall.effect.kind() != mir::MirCallEffectKind::NoActivation ||
      callerCall.destination.local() != resultTemporary.id ||
      callerCall.destination.projections().size() != 0 ||
      callerCall.normalTarget != callerCont->id || callerCall.unwindTarget != zc::none) {
    return zc::none;
  }
  const auto& callerReceiverArgument = callerCall.arguments[0];
  if (callerReceiverArgument.kind() == mir::MirOperandKind::Constant ||
      callerReceiverArgument.place().local() != borrowTemporary.id ||
      callerReceiverArgument.place().projections().size() != 0) {
    return zc::none;
  }
  const auto& callerReturnValue = callerCont->terminator.returnValue().value;
  if (callerReturnValue == zc::none) { return zc::none; }
  ZC_IF_SOME(value, callerReturnValue) {
    if (value.kind() == mir::MirOperandKind::Constant ||
        value.place().local() != resultTemporary.id || value.place().projections().size() != 0) {
      return zc::none;
    }
  }

  auto callerEntryId = LirBlockId::fromOrdinal(1);
  auto callerContId = LirBlockId::fromOrdinal(2);
  auto forwarderEntryId = LirBlockId::fromOrdinal(1);
  auto forwarderContId = LirBlockId::fromOrdinal(2);
  auto leafEntryId = LirBlockId::fromOrdinal(1);
  if (callerEntryId == zc::none || callerContId == zc::none || forwarderEntryId == zc::none ||
      forwarderContId == zc::none || leafEntryId == zc::none) {
    return zc::none;
  }

  zc::Vector<Function> functions;

  // Function 0: the module initializer calling the forwarder at index 1.
  {
    zc::Vector<Statement> entryStatements;
    entryStatements.add(
        Statement::assign(ownerLocal.id.ordinal(), zc::mv(ZC_REQUIRE_NONNULL(ownerConstant))));
    entryStatements.add(
        Statement::takeAddress(borrowTemporary.id.ordinal(), ownerLocal.id.ordinal()));
    zc::Vector<Operand> arguments;
    arguments.add(Operand::localUse(borrowTemporary.id.ordinal()));
    auto callTerminator = Terminator::callFunction(
        /*calleeIndex=*/1, resultTemporary.id.ordinal(), zc::mv(arguments),
        ZC_REQUIRE_NONNULL(callerContId));
    if (callTerminator == zc::none) { return zc::none; }
    zc::Vector<BasicBlock> callerBlocks;
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerEntryId), zc::mv(entryStatements),
                                ZC_REQUIRE_NONNULL(zc::mv(callTerminator))));
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerContId),
                                Terminator::returnLocal(resultTemporary.id.ordinal())));
    zc::Vector<Local> noParameters;
    zc::Vector<Local> locals;
    locals.add(Local(ownerLocal.id.ordinal(), ownerCarrierValue));
    locals.add(Local(borrowTemporary.id.ordinal(), pointerCarrierValue));
    locals.add(Local(resultTemporary.id.ordinal(), callerCarrierValue));
    functions.add(Function(caller.owner, zc::heapString("zom.module_init"), callerCarrierValue,
                           zc::mv(noParameters), zc::mv(locals), zc::mv(callerBlocks)));
  }

  // Function 1: the forwarder, calling the leaf at index 2 with its own
  // receiver parameter slot as the sole argument.
  {
    zc::Vector<Operand> arguments;
    arguments.add(Operand::localUse(forwarderReceiverOrdinal));
    auto callTerminator = Terminator::callFunction(
        /*calleeIndex=*/2, forwarderResultOrdinal, zc::mv(arguments),
        ZC_REQUIRE_NONNULL(forwarderContId));
    if (callTerminator == zc::none) { return zc::none; }
    zc::Vector<BasicBlock> forwarderBlocks;
    zc::Vector<Statement> forwarderEntryStatements;
    forwarderBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(forwarderEntryId),
                                   zc::mv(forwarderEntryStatements),
                                   ZC_REQUIRE_NONNULL(zc::mv(callTerminator))));
    forwarderBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(forwarderContId),
                                   Terminator::returnLocal(forwarderResultOrdinal)));
    zc::Vector<Local> parameters;
    parameters.add(Local(forwarderReceiverOrdinal, pointerCarrierValue));
    zc::Vector<Local> locals;
    locals.add(Local(forwarderResultOrdinal, forwarderCarrierValue));
    functions.add(Function(forwarder.owner, zc::heapString("zom.forwarder"), forwarderCarrierValue,
                           zc::mv(parameters), zc::mv(locals), zc::mv(forwarderBlocks)));
  }

  // Function 2: the leaf method returning its scalar constant.
  {
    zc::Vector<BasicBlock> leafBlocks;
    leafBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(leafEntryId),
                              Terminator::returnInteger(ZC_REQUIRE_NONNULL(leafConstant))));
    zc::Vector<Local> parameters;
    parameters.add(Local(leafReceiver.id.ordinal(), pointerCarrierValue));
    zc::Vector<Local> noLocals;
    functions.add(Function(leaf.owner, zc::heapString("zom.leaf"), leafCarrierValue,
                           zc::mv(parameters), zc::mv(noLocals), zc::mv(leafBlocks)));
  }

  return Module(zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerReceiverVoidThenValueCallModule(
    const mir::MirFunction& caller, const mir::MirFunction& voidCallee,
    const mir::MirFunction& valueCallee, const type::SemanticTypeStore& semanticTypes) {
  // Void callee (the mutating setter): two dense parameter locals (a mutable
  // receiver pointer and one ordinary integer parameter), one block with a sole
  // Overwrite Assign copying the parameter through [Dereference, Field] into the
  // receiver field, and a value-less unit Return.
  if (voidCallee.kind != mir::MirFunctionKind::Function ||
      voidCallee.sourceDefinitionKind != identity::DefinitionKind::Method ||
      voidCallee.locals.size() != 2 || voidCallee.blocks.size() != 1) {
    return zc::none;
  }
  const auto& setterReceiver = voidCallee.locals[0];
  const auto& setterParameter = voidCallee.locals[1];
  if (setterReceiver.kind != mir::MirLocalKind::Parameter ||
      setterParameter.kind != mir::MirLocalKind::Parameter || setterReceiver.id.ordinal() != 1 ||
      setterParameter.id.ordinal() != 2) {
    return zc::none;
  }
  auto setterReceiverMutable = receiverReferenceIsMutable(setterReceiver.type, semanticTypes);
  if (setterReceiverMutable == zc::none || !ZC_ASSERT_NONNULL(setterReceiverMutable)) {
    return zc::none;
  }
  auto setterReceiverCarrier = receiverPointerCarrier(setterReceiver.type, semanticTypes);
  if (setterReceiverCarrier == zc::none) { return zc::none; }
  const auto setterReceiverCarrierValue = ZC_REQUIRE_NONNULL(setterReceiverCarrier);
  auto setterParameterCarrier = integerCarrierFor(setterParameter.type, semanticTypes);
  if (setterParameterCarrier == zc::none) { return zc::none; }
  const auto setterParameterCarrierValue = ZC_REQUIRE_NONNULL(setterParameterCarrier);
  auto setterUnitCarrier = unitCarrierFor(voidCallee.resultType, semanticTypes);
  if (setterUnitCarrier == zc::none) { return zc::none; }
  const auto setterUnitCarrierValue = ZC_REQUIRE_NONNULL(setterUnitCarrier);
  const auto& setterBlock = voidCallee.blocks[0];
  if (setterBlock.statements.size() != 1 ||
      setterBlock.terminator.kind() != mir::MirTerminatorKind::Return ||
      setterBlock.terminator.returnValue().value != zc::none) {
    return zc::none;
  }
  const auto& setterStatement = setterBlock.statements[0];
  if (setterStatement.kind() != mir::MirStatementKind::Assign) { return zc::none; }
  const auto& setterAssign = setterStatement.assignmentValue();
  const auto& setterDest = setterAssign.destination;
  const auto& setterProjections = setterDest.projections();
  if (setterAssign.initialization != mir::MirInitializationKind::Overwrite ||
      setterAssign.value.kind() != mir::MirRvalueKind::Use ||
      setterDest.local() != setterReceiver.id || setterDest.rootType() != setterReceiver.type ||
      setterDest.resultType() != setterParameter.type || setterProjections.size() != 2) {
    return zc::none;
  }
  if (setterProjections[0].kind() != mir::MirProjectionKind::Dereference ||
      setterProjections[0].inputType() != setterReceiver.type ||
      setterProjections[1].kind() != mir::MirProjectionKind::Field ||
      setterProjections[1].resultType() != setterParameter.type ||
      setterProjections[0].resultType() != setterProjections[1].inputType()) {
    return zc::none;
  }
  const auto& setterRhs = setterAssign.value.useValue().operand;
  if (setterRhs.kind() == mir::MirOperandKind::Constant ||
      setterRhs.place().local() != setterParameter.id ||
      setterRhs.place().projections().size() != 0 ||
      setterRhs.place().rootType() != setterParameter.type ||
      setterRhs.place().resultType() != setterParameter.type) {
    return zc::none;
  }

  // Value callee (the shared getter): one shared receiver parameter, one empty
  // block, and a [Dereference, Field] copy of the receiver field.
  if (valueCallee.kind != mir::MirFunctionKind::Function ||
      valueCallee.sourceDefinitionKind != identity::DefinitionKind::Method ||
      valueCallee.locals.size() != 1 || valueCallee.blocks.size() != 1) {
    return zc::none;
  }
  const auto& getterReceiver = valueCallee.locals[0];
  if (getterReceiver.kind != mir::MirLocalKind::Parameter || getterReceiver.id.ordinal() != 1) {
    return zc::none;
  }
  auto getterReceiverMutable = receiverReferenceIsMutable(getterReceiver.type, semanticTypes);
  if (getterReceiverMutable == zc::none || ZC_ASSERT_NONNULL(getterReceiverMutable)) {
    return zc::none;
  }
  auto getterReceiverCarrier = receiverPointerCarrier(getterReceiver.type, semanticTypes);
  if (getterReceiverCarrier == zc::none) { return zc::none; }
  const auto getterReceiverCarrierValue = ZC_REQUIRE_NONNULL(getterReceiverCarrier);
  auto getterCarrier = integerCarrierFor(valueCallee.resultType, semanticTypes);
  if (getterCarrier == zc::none) { return zc::none; }
  const auto getterCarrierValue = ZC_REQUIRE_NONNULL(getterCarrier);
  const auto& getterBlock = valueCallee.blocks[0];
  if (getterBlock.statements.size() != 0 ||
      getterBlock.terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& getterReturn = getterBlock.terminator.returnValue().value;
  if (getterReturn == zc::none) { return zc::none; }
  {
    const auto& returned = ZC_ASSERT_NONNULL(getterReturn);
    if (returned.kind() == mir::MirOperandKind::Constant) { return zc::none; }
    const auto& place = returned.place();
    if (place.local() != getterReceiver.id || place.rootType() != getterReceiver.type ||
        place.resultType() != valueCallee.resultType || place.projections().size() != 2 ||
        place.projections()[0].kind() != mir::MirProjectionKind::Dereference ||
        place.projections()[0].inputType() != getterReceiver.type ||
        place.projections()[1].kind() != mir::MirProjectionKind::Field ||
        place.projections()[1].resultType() != valueCallee.resultType ||
        place.projections()[0].resultType() != place.projections()[1].inputType()) {
      return zc::none;
    }
  }

  // Caller: five dense locals across three blocks -- the owner UserLocal, a
  // mutable borrow temporary, the unread unit call-destination temporary, a
  // shared borrow temporary, and the value call result temporary.
  if (caller.kind != mir::MirFunctionKind::Function ||
      caller.sourceDefinitionKind != identity::DefinitionKind::Function ||
      caller.locals.size() != 5 || caller.blocks.size() != 3 ||
      caller.resultType != valueCallee.resultType) {
    return zc::none;
  }
  const auto& ownerLocal = caller.locals[0];
  const auto& borrowMutTemporary = caller.locals[1];
  const auto& unitTemporary = caller.locals[2];
  const auto& borrowShTemporary = caller.locals[3];
  const auto& resultTemporary = caller.locals[4];
  if (ownerLocal.kind != mir::MirLocalKind::UserLocal ||
      borrowMutTemporary.kind != mir::MirLocalKind::Temporary ||
      unitTemporary.kind != mir::MirLocalKind::Temporary ||
      borrowShTemporary.kind != mir::MirLocalKind::Temporary ||
      resultTemporary.kind != mir::MirLocalKind::Temporary) {
    return zc::none;
  }
  for (size_t i = 0; i < caller.locals.size(); ++i) {
    if (caller.locals[i].id.ordinal() != i + 1) { return zc::none; }
  }
  auto borrowMutIsMutable = receiverReferenceIsMutable(borrowMutTemporary.type, semanticTypes);
  auto borrowShIsMutable = receiverReferenceIsMutable(borrowShTemporary.type, semanticTypes);
  if (borrowMutIsMutable == zc::none || !ZC_ASSERT_NONNULL(borrowMutIsMutable) ||
      borrowShIsMutable == zc::none || ZC_ASSERT_NONNULL(borrowShIsMutable)) {
    return zc::none;
  }
  if (unitCarrierFor(unitTemporary.type, semanticTypes) == zc::none ||
      resultTemporary.type != caller.resultType) {
    return zc::none;
  }
  auto callerCarrier = integerCarrierFor(caller.resultType, semanticTypes);
  if (callerCarrier == zc::none) { return zc::none; }
  const auto callerCarrierValue = ZC_REQUIRE_NONNULL(callerCarrier);

  const auto& entry = caller.blocks[0];
  const auto* continuation = mir::findCallContinuation(caller, entry);
  if (continuation == nullptr) { return zc::none; }
  const auto* tail = mir::findCallContinuation(caller, *continuation);
  if (tail == nullptr) { return zc::none; }
  if (entry.statements.size() != 5 || entry.terminator.kind() != mir::MirTerminatorKind::Call ||
      continuation->statements.size() != 3 ||
      continuation->terminator.kind() != mir::MirTerminatorKind::Call ||
      tail->statements.size() != 0 || tail->terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  if (entry.statements[0].kind() != mir::MirStatementKind::StorageLive ||
      entry.statements[0].storageLocal() != ownerLocal.id ||
      entry.statements[1].kind() != mir::MirStatementKind::Assign ||
      entry.statements[2].kind() != mir::MirStatementKind::StorageLive ||
      entry.statements[2].storageLocal() != borrowMutTemporary.id ||
      entry.statements[3].kind() != mir::MirStatementKind::BorrowCreation ||
      entry.statements[4].kind() != mir::MirStatementKind::StorageLive ||
      entry.statements[4].storageLocal() != unitTemporary.id) {
    return zc::none;
  }
  if (continuation->statements[0].kind() != mir::MirStatementKind::StorageLive ||
      continuation->statements[0].storageLocal() != borrowShTemporary.id ||
      continuation->statements[1].kind() != mir::MirStatementKind::BorrowCreation ||
      continuation->statements[2].kind() != mir::MirStatementKind::StorageLive ||
      continuation->statements[2].storageLocal() != resultTemporary.id) {
    return zc::none;
  }
  // The owner folds from a one-element nominal aggregate of a scalar constant.
  const auto& initialization = entry.statements[1].assignmentValue();
  if (initialization.initialization != mir::MirInitializationKind::Initialize ||
      initialization.destination.local() != ownerLocal.id ||
      initialization.destination.projections().size() != 0 ||
      initialization.value.kind() != mir::MirRvalueKind::NominalAggregate) {
    return zc::none;
  }
  const auto& aggregate = initialization.value.nominalAggregateValue();
  if (aggregate.type != ownerLocal.type || aggregate.elements.size() != 1) { return zc::none; }
  const auto& elementOperand = aggregate.elements[0].operand;
  if (elementOperand.kind() != mir::MirOperandKind::Constant) { return zc::none; }
  auto ownerCarrier = integerCarrierFor(elementOperand.constantValue().type, semanticTypes);
  if (ownerCarrier == zc::none) { return zc::none; }
  const auto ownerCarrierValue = ZC_REQUIRE_NONNULL(ownerCarrier);
  auto ownerConstant = lirOperandFor(elementOperand, ownerCarrierValue);
  if (ownerConstant == zc::none) { return zc::none; }
  // The two receiver borrows are distinct, each sourced from the owner slot.
  const auto& mutableBorrow = entry.statements[3].borrowCreationValue();
  const auto& sharedBorrow = continuation->statements[1].borrowCreationValue();
  if (mutableBorrow.kind != mir::MirBorrowKind::Mutable ||
      mutableBorrow.destination.local() != borrowMutTemporary.id ||
      mutableBorrow.destination.projections().size() != 0 ||
      mutableBorrow.source.local() != ownerLocal.id ||
      mutableBorrow.source.projections().size() != 0 ||
      sharedBorrow.kind != mir::MirBorrowKind::Shared ||
      sharedBorrow.destination.local() != borrowShTemporary.id ||
      sharedBorrow.destination.projections().size() != 0 ||
      sharedBorrow.source.local() != ownerLocal.id ||
      sharedBorrow.source.projections().size() != 0) {
    return zc::none;
  }
  // The mutating call targets the setter, activating the mutable borrow and
  // writing its (unread) unit result into the unit temporary.
  const auto& voidCall = entry.terminator.callValue();
  if (!voidCall.callee.isSourceFor(voidCallee.owner) || voidCall.arguments.size() != 2 ||
      voidCall.effect.kind() != mir::MirCallEffectKind::ActivateMutableReceiver ||
      voidCall.destination.local() != unitTemporary.id ||
      voidCall.destination.projections().size() != 0 || voidCall.normalTarget != continuation->id ||
      voidCall.unwindTarget != zc::none) {
    return zc::none;
  }
  {
    auto activated = voidCall.effect.activatedMutableReceiver();
    if (activated == zc::none || ZC_ASSERT_NONNULL(activated) != borrowMutTemporary.id) {
      return zc::none;
    }
  }
  if (voidCall.arguments[0].kind() == mir::MirOperandKind::Constant ||
      voidCall.arguments[0].place().local() != borrowMutTemporary.id ||
      voidCall.arguments[0].place().projections().size() != 0 ||
      voidCall.arguments[1].kind() != mir::MirOperandKind::Constant ||
      voidCall.arguments[1].constantValue().type != setterParameter.type) {
    return zc::none;
  }
  auto setterArgument = lirOperandFor(voidCall.arguments[1], setterParameterCarrierValue);
  if (setterArgument == zc::none) { return zc::none; }
  // The shared call targets the getter with the shared borrow as its sole
  // argument and stores the field value into the result temporary.
  const auto& valueCall = continuation->terminator.callValue();
  if (!valueCall.callee.isSourceFor(valueCallee.owner) || valueCall.arguments.size() != 1 ||
      valueCall.effect.kind() != mir::MirCallEffectKind::NoActivation ||
      valueCall.destination.local() != resultTemporary.id ||
      valueCall.destination.projections().size() != 0 || valueCall.normalTarget != tail->id ||
      valueCall.unwindTarget != zc::none) {
    return zc::none;
  }
  if (valueCall.arguments[0].kind() == mir::MirOperandKind::Constant ||
      valueCall.arguments[0].place().local() != borrowShTemporary.id ||
      valueCall.arguments[0].place().projections().size() != 0) {
    return zc::none;
  }
  {
    const auto& returned = tail->terminator.returnValue().value;
    if (returned == zc::none) { return zc::none; }
    const auto& value = ZC_ASSERT_NONNULL(returned);
    if (value.kind() == mir::MirOperandKind::Constant ||
        value.place().local() != resultTemporary.id || value.place().projections().size() != 0) {
      return zc::none;
    }
  }

  // Dense LIR renumbering: the MIR unit destination temporary (ordinal 3) is
  // never materialized, so the five MIR locals collapse to four LIR slots.
  zc::Vector<uint32_t> lirOrdinalFor;
  uint32_t nextOrdinal = 1;
  for (const auto& local : caller.locals) {
    const bool droppedUnitTemp =
        &local == &caller.locals[2] && unitCarrierFor(local.type, semanticTypes) != zc::none;
    lirOrdinalFor.add(droppedUnitTemp ? 0 : nextOrdinal++);
  }
  ZC_IREQUIRE(nextOrdinal == 5, "four materialized caller slots after the unit drop");

  auto callerBb1 = LirBlockId::fromOrdinal(1);
  auto callerBb2 = LirBlockId::fromOrdinal(2);
  auto callerBb3 = LirBlockId::fromOrdinal(3);
  auto setterEntryId = LirBlockId::fromOrdinal(1);
  auto getterEntryId = LirBlockId::fromOrdinal(1);
  if (callerBb1 == zc::none || callerBb2 == zc::none || callerBb3 == zc::none ||
      setterEntryId == zc::none || getterEntryId == zc::none) {
    return zc::none;
  }

  zc::Vector<Function> functions;

  // Function 0: the module initializer. The unit call has no destination; the
  // getter call stores into the dense result slot (ordinal 4).
  {
    zc::Vector<Statement> bb1Statements;
    bb1Statements.add(
        Statement::assign(lirOrdinalFor[0], zc::mv(ZC_ASSERT_NONNULL(ownerConstant))));
    bb1Statements.add(Statement::takeAddress(lirOrdinalFor[1], lirOrdinalFor[0]));
    zc::Vector<Operand> voidArguments;
    voidArguments.add(Operand::localUse(lirOrdinalFor[1]));
    voidArguments.add(zc::mv(ZC_ASSERT_NONNULL(setterArgument)));
    auto voidTerminator = Terminator::callVoidFunction(
        /*calleeIndex=*/1, zc::mv(voidArguments), ZC_REQUIRE_NONNULL(callerBb2));
    if (voidTerminator == zc::none) { return zc::none; }

    zc::Vector<Statement> bb2Statements;
    bb2Statements.add(Statement::takeAddress(lirOrdinalFor[3], lirOrdinalFor[0]));
    zc::Vector<Operand> valueArguments;
    valueArguments.add(Operand::localUse(lirOrdinalFor[3]));
    auto valueTerminator = Terminator::callFunction(
        /*calleeIndex=*/2, lirOrdinalFor[4], zc::mv(valueArguments), ZC_REQUIRE_NONNULL(callerBb3));
    if (valueTerminator == zc::none) { return zc::none; }

    zc::Vector<BasicBlock> callerBlocks;
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerBb1), zc::mv(bb1Statements),
                                ZC_REQUIRE_NONNULL(zc::mv(voidTerminator))));
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerBb2), zc::mv(bb2Statements),
                                ZC_REQUIRE_NONNULL(zc::mv(valueTerminator))));
    callerBlocks.add(
        BasicBlock(ZC_REQUIRE_NONNULL(callerBb3), Terminator::returnLocal(lirOrdinalFor[4])));

    zc::Vector<Local> noParameters;
    zc::Vector<Local> locals;
    locals.add(Local(lirOrdinalFor[0], ownerCarrierValue));
    locals.add(Local(lirOrdinalFor[1], setterReceiverCarrierValue));
    locals.add(Local(lirOrdinalFor[3], getterReceiverCarrierValue));
    locals.add(Local(lirOrdinalFor[4], callerCarrierValue));
    functions.add(Function(caller.owner, zc::heapString("zom.module_init"), callerCarrierValue,
                           zc::mv(noParameters), zc::mv(locals), zc::mv(callerBlocks)));
  }

  // Function 1: the mutating setter. It stores the ordinary parameter into the
  // receiver field at offset zero and returns no value.
  {
    zc::Vector<Statement> setterStatements;
    setterStatements.add(Statement::storeField(setterReceiver.id.ordinal(),
                                               Operand::localUse(setterParameter.id.ordinal()),
                                               /*fieldOffsetBytes=*/0));
    zc::Vector<BasicBlock> setterBlocks;
    setterBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(setterEntryId), zc::mv(setterStatements),
                                Terminator::returnVoid()));
    zc::Vector<Local> parameters;
    parameters.add(Local(setterReceiver.id.ordinal(), setterReceiverCarrierValue));
    parameters.add(Local(setterParameter.id.ordinal(), setterParameterCarrierValue));
    zc::Vector<Local> noLocals;
    functions.add(Function(voidCallee.owner, zc::heapString("zom.setter"), setterUnitCarrierValue,
                           zc::mv(parameters), zc::mv(noLocals), zc::mv(setterBlocks)));
  }

  // Function 2: the shared getter. It loads the receiver field at offset zero
  // into a synthesized result slot and returns it.
  {
    const uint32_t resultOrdinal = getterReceiver.id.ordinal() + 1;
    zc::Vector<Statement> getterStatements;
    getterStatements.add(
        Statement::loadField(resultOrdinal, getterReceiver.id.ordinal(), /*fieldOffsetBytes=*/0));
    zc::Vector<BasicBlock> getterBlocks;
    getterBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(getterEntryId), zc::mv(getterStatements),
                                Terminator::returnLocal(resultOrdinal)));
    zc::Vector<Local> parameters;
    parameters.add(Local(getterReceiver.id.ordinal(), getterReceiverCarrierValue));
    zc::Vector<Local> locals;
    locals.add(Local(resultOrdinal, getterCarrierValue));
    functions.add(Function(valueCallee.owner, zc::heapString("zom.getter"), getterCarrierValue,
                           zc::mv(parameters), zc::mv(locals), zc::mv(getterBlocks)));
  }

  return Module(zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerReceiverCallTwiceModule(
    const mir::MirFunction& caller, const mir::MirFunction& callee,
    const type::SemanticTypeStore& semanticTypes) {
  // Callee: a shared Method with one receiver parameter local, one empty block,
  // and a scalar-constant return. Both call sites target this same method.
  if (callee.kind != mir::MirFunctionKind::Function ||
      callee.sourceDefinitionKind != identity::DefinitionKind::Method ||
      callee.locals.size() != 1 || callee.blocks.size() != 1) {
    return zc::none;
  }
  const auto& leafReceiver = callee.locals[0];
  if (leafReceiver.kind != mir::MirLocalKind::Parameter || leafReceiver.id.ordinal() != 1) {
    return zc::none;
  }
  auto leafReceiverMutable = receiverReferenceIsMutable(leafReceiver.type, semanticTypes);
  if (leafReceiverMutable == zc::none || ZC_ASSERT_NONNULL(leafReceiverMutable)) {
    return zc::none;
  }
  auto leafReceiverCarrier = receiverPointerCarrier(leafReceiver.type, semanticTypes);
  if (leafReceiverCarrier == zc::none) { return zc::none; }
  const auto leafReceiverCarrierValue = ZC_REQUIRE_NONNULL(leafReceiverCarrier);
  auto leafCarrier = integerCarrierFor(callee.resultType, semanticTypes);
  if (leafCarrier == zc::none) { return zc::none; }
  const auto leafCarrierValue = ZC_REQUIRE_NONNULL(leafCarrier);
  const auto& leafBlock = callee.blocks[0];
  if (leafBlock.statements.size() != 0 ||
      leafBlock.terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& leafReturn = leafBlock.terminator.returnValue().value;
  if (leafReturn == zc::none) { return zc::none; }
  zc::Maybe<IntegerConstant> leafConstant;
  {
    const auto& returned = ZC_ASSERT_NONNULL(leafReturn);
    if (returned.kind() != mir::MirOperandKind::Constant ||
        returned.constantValue().type != callee.resultType) {
      return zc::none;
    }
    const auto integer = returned.constantValue().value.integerValue();
    if (integer == zc::none) { return zc::none; }
    auto bits = zeroExtendedBits(ZC_REQUIRE_NONNULL(integer), leafCarrierValue.integerWidth());
    if (bits == zc::none) { return zc::none; }
    leafConstant = IntegerConstant::from(leafCarrierValue, ZC_REQUIRE_NONNULL(bits));
  }

  // Caller: five dense locals across three blocks -- the owner UserLocal, two
  // shared borrow temporaries, the dead first-call result temporary, and the
  // live second-call result temporary.
  if (caller.kind != mir::MirFunctionKind::Function ||
      caller.sourceDefinitionKind != identity::DefinitionKind::Function ||
      caller.locals.size() != 5 || caller.blocks.size() != 3 ||
      caller.resultType != callee.resultType) {
    return zc::none;
  }
  const auto& ownerLocal = caller.locals[0];
  const auto& borrowOneTemporary = caller.locals[1];
  const auto& deadResultTemporary = caller.locals[2];
  const auto& borrowTwoTemporary = caller.locals[3];
  const auto& resultTemporary = caller.locals[4];
  if (ownerLocal.kind != mir::MirLocalKind::UserLocal ||
      borrowOneTemporary.kind != mir::MirLocalKind::Temporary ||
      deadResultTemporary.kind != mir::MirLocalKind::Temporary ||
      borrowTwoTemporary.kind != mir::MirLocalKind::Temporary ||
      resultTemporary.kind != mir::MirLocalKind::Temporary) {
    return zc::none;
  }
  for (size_t i = 0; i < caller.locals.size(); ++i) {
    if (caller.locals[i].id.ordinal() != i + 1) { return zc::none; }
  }
  auto borrowOneMutable = receiverReferenceIsMutable(borrowOneTemporary.type, semanticTypes);
  auto borrowTwoMutable = receiverReferenceIsMutable(borrowTwoTemporary.type, semanticTypes);
  if (borrowOneMutable == zc::none || ZC_ASSERT_NONNULL(borrowOneMutable) ||
      borrowTwoMutable == zc::none || ZC_ASSERT_NONNULL(borrowTwoMutable)) {
    return zc::none;
  }
  if (deadResultTemporary.type != caller.resultType || resultTemporary.type != caller.resultType) {
    return zc::none;
  }
  auto callerCarrier = integerCarrierFor(caller.resultType, semanticTypes);
  if (callerCarrier == zc::none) { return zc::none; }
  const auto callerCarrierValue = ZC_REQUIRE_NONNULL(callerCarrier);

  const auto& entry = caller.blocks[0];
  const auto* continuation = mir::findCallContinuation(caller, entry);
  if (continuation == nullptr) { return zc::none; }
  const auto* tail = mir::findCallContinuation(caller, *continuation);
  if (tail == nullptr) { return zc::none; }
  if (entry.statements.size() != 5 || entry.terminator.kind() != mir::MirTerminatorKind::Call ||
      continuation->statements.size() != 3 ||
      continuation->terminator.kind() != mir::MirTerminatorKind::Call ||
      tail->statements.size() != 0 || tail->terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  if (entry.statements[0].kind() != mir::MirStatementKind::StorageLive ||
      entry.statements[0].storageLocal() != ownerLocal.id ||
      entry.statements[1].kind() != mir::MirStatementKind::Assign ||
      entry.statements[2].kind() != mir::MirStatementKind::StorageLive ||
      entry.statements[2].storageLocal() != borrowOneTemporary.id ||
      entry.statements[3].kind() != mir::MirStatementKind::BorrowCreation ||
      entry.statements[4].kind() != mir::MirStatementKind::StorageLive ||
      entry.statements[4].storageLocal() != deadResultTemporary.id) {
    return zc::none;
  }
  if (continuation->statements[0].kind() != mir::MirStatementKind::StorageLive ||
      continuation->statements[0].storageLocal() != borrowTwoTemporary.id ||
      continuation->statements[1].kind() != mir::MirStatementKind::BorrowCreation ||
      continuation->statements[2].kind() != mir::MirStatementKind::StorageLive ||
      continuation->statements[2].storageLocal() != resultTemporary.id) {
    return zc::none;
  }
  // The owner folds from a one-element nominal aggregate of a scalar constant.
  const auto& initialization = entry.statements[1].assignmentValue();
  if (initialization.initialization != mir::MirInitializationKind::Initialize ||
      initialization.destination.local() != ownerLocal.id ||
      initialization.destination.projections().size() != 0 ||
      initialization.value.kind() != mir::MirRvalueKind::NominalAggregate) {
    return zc::none;
  }
  const auto& aggregate = initialization.value.nominalAggregateValue();
  if (aggregate.type != ownerLocal.type || aggregate.elements.size() != 1) { return zc::none; }
  const auto& elementOperand = aggregate.elements[0].operand;
  if (elementOperand.kind() != mir::MirOperandKind::Constant) { return zc::none; }
  auto ownerCarrier = integerCarrierFor(elementOperand.constantValue().type, semanticTypes);
  if (ownerCarrier == zc::none) { return zc::none; }
  const auto ownerCarrierValue = ZC_REQUIRE_NONNULL(ownerCarrier);
  auto ownerConstant = lirOperandFor(elementOperand, ownerCarrierValue);
  if (ownerConstant == zc::none) { return zc::none; }
  // Both receiver borrows are shared, each sourced from the owner slot.
  const auto& borrowOne = entry.statements[3].borrowCreationValue();
  const auto& borrowTwo = continuation->statements[1].borrowCreationValue();
  if (borrowOne.kind != mir::MirBorrowKind::Shared ||
      borrowOne.destination.local() != borrowOneTemporary.id ||
      borrowOne.destination.projections().size() != 0 ||
      borrowOne.source.local() != ownerLocal.id || borrowOne.source.projections().size() != 0 ||
      borrowTwo.kind != mir::MirBorrowKind::Shared ||
      borrowTwo.destination.local() != borrowTwoTemporary.id ||
      borrowTwo.destination.projections().size() != 0 ||
      borrowTwo.source.local() != ownerLocal.id || borrowTwo.source.projections().size() != 0) {
    return zc::none;
  }
  // The first call targets the leaf with the first shared borrow as its sole
  // argument, stores its (dead) result into the dead-result temporary, and
  // falls through to the continuation->
  const auto& firstCall = entry.terminator.callValue();
  if (!firstCall.callee.isSourceFor(callee.owner) || firstCall.arguments.size() != 1 ||
      firstCall.effect.kind() != mir::MirCallEffectKind::NoActivation ||
      firstCall.destination.local() != deadResultTemporary.id ||
      firstCall.destination.projections().size() != 0 ||
      firstCall.normalTarget != continuation->id || firstCall.unwindTarget != zc::none) {
    return zc::none;
  }
  if (firstCall.arguments[0].kind() == mir::MirOperandKind::Constant ||
      firstCall.arguments[0].place().local() != borrowOneTemporary.id ||
      firstCall.arguments[0].place().projections().size() != 0) {
    return zc::none;
  }
  // The second call targets the same leaf with the second shared borrow and
  // stores the live result into the result temporary.
  const auto& secondCall = continuation->terminator.callValue();
  if (!secondCall.callee.isSourceFor(callee.owner) || secondCall.arguments.size() != 1 ||
      secondCall.effect.kind() != mir::MirCallEffectKind::NoActivation ||
      secondCall.destination.local() != resultTemporary.id ||
      secondCall.destination.projections().size() != 0 || secondCall.normalTarget != tail->id ||
      secondCall.unwindTarget != zc::none) {
    return zc::none;
  }
  if (secondCall.arguments[0].kind() == mir::MirOperandKind::Constant ||
      secondCall.arguments[0].place().local() != borrowTwoTemporary.id ||
      secondCall.arguments[0].place().projections().size() != 0) {
    return zc::none;
  }
  {
    const auto& returned = tail->terminator.returnValue().value;
    if (returned == zc::none) { return zc::none; }
    const auto& value = ZC_ASSERT_NONNULL(returned);
    if (value.kind() == mir::MirOperandKind::Constant ||
        value.place().local() != resultTemporary.id || value.place().projections().size() != 0) {
      return zc::none;
    }
  }

  auto callerBb1 = LirBlockId::fromOrdinal(1);
  auto callerBb2 = LirBlockId::fromOrdinal(2);
  auto callerBb3 = LirBlockId::fromOrdinal(3);
  auto leafEntryId = LirBlockId::fromOrdinal(1);
  if (callerBb1 == zc::none || callerBb2 == zc::none || callerBb3 == zc::none ||
      leafEntryId == zc::none) {
    return zc::none;
  }

  zc::Vector<Function> functions;

  // Function 0: the module initializer. The first call stores into the dead
  // result slot (ordinal 3); the second call stores into the live result slot
  // (ordinal 5) which the tail block returns.
  {
    zc::Vector<Statement> bb1Statements;
    bb1Statements.add(
        Statement::assign(ownerLocal.id.ordinal(), zc::mv(ZC_ASSERT_NONNULL(ownerConstant))));
    bb1Statements.add(
        Statement::takeAddress(borrowOneTemporary.id.ordinal(), ownerLocal.id.ordinal()));
    zc::Vector<Operand> firstArguments;
    firstArguments.add(Operand::localUse(borrowOneTemporary.id.ordinal()));
    auto firstTerminator = Terminator::callFunction(
        /*calleeIndex=*/1, deadResultTemporary.id.ordinal(), zc::mv(firstArguments),
        ZC_REQUIRE_NONNULL(callerBb2));
    if (firstTerminator == zc::none) { return zc::none; }

    zc::Vector<Statement> bb2Statements;
    bb2Statements.add(
        Statement::takeAddress(borrowTwoTemporary.id.ordinal(), ownerLocal.id.ordinal()));
    zc::Vector<Operand> secondArguments;
    secondArguments.add(Operand::localUse(borrowTwoTemporary.id.ordinal()));
    auto secondTerminator = Terminator::callFunction(
        /*calleeIndex=*/1, resultTemporary.id.ordinal(), zc::mv(secondArguments),
        ZC_REQUIRE_NONNULL(callerBb3));
    if (secondTerminator == zc::none) { return zc::none; }

    zc::Vector<BasicBlock> callerBlocks;
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerBb1), zc::mv(bb1Statements),
                                ZC_REQUIRE_NONNULL(zc::mv(firstTerminator))));
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerBb2), zc::mv(bb2Statements),
                                ZC_REQUIRE_NONNULL(zc::mv(secondTerminator))));
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerBb3),
                                Terminator::returnLocal(resultTemporary.id.ordinal())));

    zc::Vector<Local> noParameters;
    zc::Vector<Local> locals;
    locals.add(Local(ownerLocal.id.ordinal(), ownerCarrierValue));
    locals.add(Local(borrowOneTemporary.id.ordinal(), leafReceiverCarrierValue));
    locals.add(Local(deadResultTemporary.id.ordinal(), callerCarrierValue));
    locals.add(Local(borrowTwoTemporary.id.ordinal(), leafReceiverCarrierValue));
    locals.add(Local(resultTemporary.id.ordinal(), callerCarrierValue));
    functions.add(Function(caller.owner, zc::heapString("zom.module_init"), callerCarrierValue,
                           zc::mv(noParameters), zc::mv(locals), zc::mv(callerBlocks)));
  }

  // Function 1: the leaf method. It returns the scalar constant directly.
  {
    zc::Vector<BasicBlock> leafBlocks;
    leafBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(leafEntryId),
                              Terminator::returnInteger(ZC_REQUIRE_NONNULL(leafConstant))));
    zc::Vector<Local> parameters;
    parameters.add(Local(leafReceiver.id.ordinal(), leafReceiverCarrierValue));
    zc::Vector<Local> noLocals;
    functions.add(Function(callee.owner, zc::heapString("zom.leaf"), leafCarrierValue,
                           zc::mv(parameters), zc::mv(noLocals), zc::mv(leafBlocks)));
  }

  return Module(zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerErrorUnwrapCallModule(
    const mir::MirFunction& caller, const mir::MirFunction& callee,
    const type::SemanticTypeStore& semanticTypes) {
  // Callee: one block returning either a scalar constant (no locals) or its own
  // single parameter. Both are the same LIR function with an optional parameter
  // slot, so one entry serves `f()!!` and `f(41)!!`.
  if (callee.kind != mir::MirFunctionKind::Function || callee.blocks.size() != 1 ||
      callee.locals.size() > 1) {
    return zc::none;
  }
  auto calleeCarrier = integerCarrierFor(callee.resultType, semanticTypes);
  if (calleeCarrier == zc::none) { return zc::none; }
  const auto calleeCarrierValue = ZC_REQUIRE_NONNULL(calleeCarrier);
  const auto& calleeBlock = callee.blocks[0];
  if (calleeBlock.statements.size() != 0 ||
      calleeBlock.terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& calleeReturn = calleeBlock.terminator.returnValue().value;
  if (calleeReturn == zc::none) { return zc::none; }
  // The optional parameter slot. Its presence is independent of what the block
  // returns: a callee may read its parameter or ignore it.
  zc::Maybe<mir::MirLocalId> calleeParameterId;
  if (callee.locals.size() == 1) {
    const auto& calleeParameter = callee.locals[0];
    if (calleeParameter.kind != mir::MirLocalKind::Parameter ||
        calleeParameter.type != callee.resultType) {
      return zc::none;
    }
    calleeParameterId = calleeParameter.id;
  }
  zc::Maybe<IntegerConstant> calleeConstant;
  bool calleeReturnsParameter = false;
  ZC_IF_SOME(value, calleeReturn) {
    if (value.kind() == mir::MirOperandKind::Constant) {
      if (value.constantValue().type != callee.resultType) { return zc::none; }
      const auto integer = value.constantValue().value.integerValue();
      if (integer == zc::none) { return zc::none; }
      auto bits = zeroExtendedBits(ZC_REQUIRE_NONNULL(integer), calleeCarrierValue.integerWidth());
      if (bits == zc::none) { return zc::none; }
      calleeConstant = IntegerConstant::from(calleeCarrierValue, ZC_REQUIRE_NONNULL(bits));
      if (calleeConstant == zc::none) { return zc::none; }
    } else {
      if (value.place().projections().size() != 0 || calleeParameterId == zc::none ||
          value.place().local() != ZC_REQUIRE_NONNULL(calleeParameterId)) {
        return zc::none;
      }
      calleeReturnsParameter = true;
    }
  }

  // Caller: P leading parameter locals, a scalar call-result Temporary, a tag
  // temp (i32, unused in LIR), a bool temp, and a FunctionResult.  The 4-block
  // CFG is entry (Call), test (Compare + CondBranch), trap (Unreachable), and
  // success (Assign + ReturnLocal).  The callee either returns a constant or
  // its own parameter, so the error-unwrap tag test is trivially true; the LIR
  // compares two constant true values and the success block copies the scalar
  // call result.
  if (caller.kind != mir::MirFunctionKind::Function || caller.blocks.size() != 4 ||
      caller.resultType != callee.resultType) {
    return zc::none;
  }
  size_t callerParameterCount = 0;
  while (callerParameterCount < caller.locals.size() &&
         caller.locals[callerParameterCount].kind == mir::MirLocalKind::Parameter) {
    ++callerParameterCount;
  }
  const size_t trailingCount = caller.locals.size() - callerParameterCount;
  if (trailingCount != 4) { return zc::none; }

  const auto& temporaryLocal = caller.locals[callerParameterCount];
  const auto& tagTempLocal = caller.locals[callerParameterCount + 1];
  const auto& boolTempLocal = caller.locals[callerParameterCount + 2];
  const auto& resultLocal = caller.locals[callerParameterCount + 3];
  if (temporaryLocal.kind != mir::MirLocalKind::Temporary ||
      tagTempLocal.kind != mir::MirLocalKind::Temporary ||
      boolTempLocal.kind != mir::MirLocalKind::Temporary ||
      resultLocal.kind != mir::MirLocalKind::FunctionResult ||
      resultLocal.type != caller.resultType) {
    return zc::none;
  }

  auto callerCarrier = integerCarrierFor(caller.resultType, semanticTypes);
  if (callerCarrier == zc::none) { return zc::none; }
  const auto callerCarrierValue = ZC_REQUIRE_NONNULL(callerCarrier);
  auto tagCarrier = ValueType::integer(IntegerBitWidth::Bit32);
  if (tagCarrier == zc::none) { return zc::none; }
  const auto tagCarrierValue = ZC_REQUIRE_NONNULL(tagCarrier);
  auto boolCarrier = ValueType::integer(IntegerBitWidth::Bit1);
  if (boolCarrier == zc::none) { return zc::none; }
  const auto boolCarrierValue = ZC_REQUIRE_NONNULL(boolCarrier);

  const auto& entry = caller.blocks[0];
  const auto* test = mir::findCallContinuation(caller, entry);
  if (test == nullptr || test->terminator.kind() != mir::MirTerminatorKind::SwitchInt) {
    return zc::none;
  }
  const auto& testSwitch = test->terminator.switchIntValue();
  if (testSwitch.arms.size() != 2) { return zc::none; }
  const auto* success = mir::findBlockById(caller, testSwitch.arms[0].target);
  const auto* trap = mir::findBlockById(caller, testSwitch.defaultTarget);
  if (success == nullptr || trap == nullptr ||
      entry.terminator.kind() != mir::MirTerminatorKind::Call ||
      trap->terminator.kind() != mir::MirTerminatorKind::Unreachable ||
      success->terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& call = entry.terminator.callValue();
  if (call.arguments.size() > 1 || call.destination.projections().size() != 0 ||
      call.normalTarget != test->id || call.unwindTarget != zc::none ||
      !call.callee.isSourceFor(callee.owner)) {
    return zc::none;
  }
  // The call carries one argument exactly when the callee declares a parameter.
  if (call.arguments.size() != (calleeParameterId != zc::none ? 1u : 0u)) { return zc::none; }
  if (entry.statements.size() != 1 ||
      entry.statements[0].kind() != mir::MirStatementKind::StorageLive ||
      entry.statements[0].storageLocal() != temporaryLocal.id ||
      call.destination.local() != temporaryLocal.id) {
    return zc::none;
  }

  // Lower the single argument to a constant operand or a use of a leading
  // parameter slot, exactly as `lowerCallModuleWithArgument` does.
  zc::Maybe<Operand> argumentOperand;
  if (calleeParameterId != zc::none) {
    const auto& argument = call.arguments[0];
    bool namesLeadingParameter = false;
    if (argument.kind() != mir::MirOperandKind::Constant &&
        argument.place().projections().size() == 0) {
      const uint32_t ordinal = argument.place().local().ordinal();
      for (size_t p = 0; p < callerParameterCount; ++p) {
        // The slot carrier must equal the callee parameter carrier; this slice
        // has no conversion, so any other type fails closed here rather than
        // reaching the structural verifier as a carrier mismatch.
        if (caller.locals[p].id.ordinal() == ordinal &&
            caller.locals[p].type == callee.resultType) {
          namesLeadingParameter = true;
          break;
        }
      }
    }
    if (argument.kind() == mir::MirOperandKind::Constant) {
      if (argument.constantValue().type != callee.resultType) { return zc::none; }
      argumentOperand = lirOperandFor(argument, calleeCarrierValue);
    } else if (namesLeadingParameter) {
      argumentOperand = lirOperandFor(argument, calleeCarrierValue);
    }
    if (argumentOperand == zc::none) { return zc::none; }
  }

  // Test block: StorageLive(tagTemp), Assign(tagTemp = ExtractField(T, 0)),
  // StorageLive(boolTemp), Assign(boolTemp = Comparison(Eq, tagTemp, 0)),
  // SwitchInt(copy boolTemp) [true -> success], default = trap.
  if (test->statements.size() != 4 ||
      test->statements[0].kind() != mir::MirStatementKind::StorageLive ||
      test->statements[0].storageLocal() != tagTempLocal.id ||
      test->statements[1].kind() != mir::MirStatementKind::Assign ||
      test->statements[2].kind() != mir::MirStatementKind::StorageLive ||
      test->statements[2].storageLocal() != boolTempLocal.id ||
      test->statements[3].kind() != mir::MirStatementKind::Assign) {
    return zc::none;
  }
  const auto& tagAssign = test->statements[1].assignmentValue();
  if (tagAssign.initialization != mir::MirInitializationKind::Initialize ||
      tagAssign.destination.local() != tagTempLocal.id ||
      tagAssign.destination.projections().size() != 0 ||
      tagAssign.value.kind() != mir::MirRvalueKind::ExtractField ||
      tagAssign.value.extractFieldValue().fieldIndex != 0 ||
      tagAssign.value.extractFieldValue().source.kind() != mir::MirOperandKind::Move ||
      tagAssign.value.extractFieldValue().source.place().local() != temporaryLocal.id ||
      tagAssign.value.extractFieldValue().source.place().projections().size() != 0) {
    return zc::none;
  }
  const auto& cmpAssign = test->statements[3].assignmentValue();
  if (cmpAssign.initialization != mir::MirInitializationKind::Initialize ||
      cmpAssign.destination.local() != boolTempLocal.id ||
      cmpAssign.destination.projections().size() != 0 ||
      cmpAssign.value.kind() != mir::MirRvalueKind::Comparison ||
      cmpAssign.value.comparisonValue().op != mir::MirComparisonOperator::Eq ||
      cmpAssign.value.comparisonValue().left.kind() != mir::MirOperandKind::Copy ||
      cmpAssign.value.comparisonValue().left.place().local() != tagTempLocal.id ||
      cmpAssign.value.comparisonValue().right.kind() != mir::MirOperandKind::Constant) {
    return zc::none;
  }
  if (testSwitch.discriminant.kind() != mir::MirOperandKind::Copy ||
      testSwitch.discriminant.place().local() != boolTempLocal.id) {
    return zc::none;
  }

  // Success block: StorageLive(R), Assign(R = ExtractField(T, 1)),
  // StorageDead(T), Return(R).
  const auto& successReturn = success->terminator.returnValue().value;
  if (successReturn == zc::none) { return zc::none; }
  if (success->statements.size() != 3 ||
      success->statements[0].kind() != mir::MirStatementKind::StorageLive ||
      success->statements[0].storageLocal() != resultLocal.id ||
      success->statements[1].kind() != mir::MirStatementKind::Assign ||
      success->statements[2].kind() != mir::MirStatementKind::StorageDead ||
      success->statements[2].storageLocal() != temporaryLocal.id) {
    return zc::none;
  }
  const auto& payloadAssign = success->statements[1].assignmentValue();
  if (payloadAssign.initialization != mir::MirInitializationKind::Initialize ||
      payloadAssign.destination.local() != resultLocal.id ||
      payloadAssign.destination.projections().size() != 0 ||
      payloadAssign.value.kind() != mir::MirRvalueKind::ExtractField ||
      payloadAssign.value.extractFieldValue().fieldIndex != 1 ||
      payloadAssign.value.extractFieldValue().source.kind() != mir::MirOperandKind::Move ||
      payloadAssign.value.extractFieldValue().source.place().local() != temporaryLocal.id ||
      payloadAssign.value.extractFieldValue().source.place().projections().size() != 0) {
    return zc::none;
  }
  ZC_IF_SOME(value, successReturn) {
    if (value.kind() == mir::MirOperandKind::Constant || value.place().projections().size() != 0 ||
        value.place().local() != resultLocal.id) {
      return zc::none;
    }
  }

  const uint32_t scalarResultOrdinal = temporaryLocal.id.ordinal();
  const uint32_t tagTempOrdinal = tagTempLocal.id.ordinal();
  const uint32_t boolTempOrdinal = boolTempLocal.id.ordinal();
  const uint32_t resultOrdinal = resultLocal.id.ordinal();

  auto entryId = LirBlockId::fromOrdinal(1);
  auto testId = LirBlockId::fromOrdinal(2);
  auto trapId = LirBlockId::fromOrdinal(3);
  auto successId = LirBlockId::fromOrdinal(4);
  if (entryId == zc::none || testId == zc::none || trapId == zc::none || successId == zc::none) {
    return zc::none;
  }

  // The comparison is trivially true: the callee returns a scalar directly, so
  // the error-unwrap tag is always zero (success).  Compare two constant true
  // values so the CondBranch always selects the success block.
  auto trueConstant = IntegerConstant::from(boolCarrierValue, 1);
  if (trueConstant == zc::none) { return zc::none; }

  zc::Vector<Function> functions;

  // Function 0: the caller. Its call targets function index 1 (the callee),
  // stores the scalar result into the call-result slot, then branches on a
  // trivially-true comparison and either traps or copies the result and
  // returns it.
  {
    zc::Vector<BasicBlock> callerBlocks;
    zc::Vector<Statement> entryStatements;
    zc::Vector<Operand> argumentOperands;
    ZC_IF_SOME(operand, argumentOperand) { argumentOperands.add(zc::mv(operand)); }
    auto callTerminator = Terminator::callFunction(
        /*calleeIndex=*/1, scalarResultOrdinal, zc::mv(argumentOperands),
        ZC_REQUIRE_NONNULL(testId));
    if (callTerminator == zc::none) { return zc::none; }
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(entryId), zc::mv(entryStatements),
                                ZC_REQUIRE_NONNULL(zc::mv(callTerminator))));

    zc::Vector<Statement> testStatements;
    testStatements.add(Statement::compare(boolTempOrdinal, ComparisonOp::Eq,
                                          Operand::constant(ZC_REQUIRE_NONNULL(trueConstant)),
                                          Operand::constant(ZC_REQUIRE_NONNULL(trueConstant))));
    callerBlocks.add(
        BasicBlock(ZC_REQUIRE_NONNULL(testId), zc::mv(testStatements),
                   Terminator::condBranch(boolTempOrdinal, ZC_REQUIRE_NONNULL(successId),
                                          ZC_REQUIRE_NONNULL(trapId))));

    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(trapId), Terminator::unreachable()));

    zc::Vector<Statement> successStatements;
    successStatements.add(Statement::assign(resultOrdinal, Operand::localUse(scalarResultOrdinal)));
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(successId), zc::mv(successStatements),
                                Terminator::returnLocal(resultOrdinal)));

    zc::Vector<Local> parameters;
    for (size_t p = 0; p < callerParameterCount; ++p) {
      auto carrier = integerCarrierFor(caller.locals[p].type, semanticTypes);
      if (carrier == zc::none) { return zc::none; }
      parameters.add(Local(caller.locals[p].id.ordinal(), ZC_REQUIRE_NONNULL(carrier)));
    }
    zc::Vector<Local> locals;
    locals.add(Local(scalarResultOrdinal, callerCarrierValue));
    locals.add(Local(tagTempOrdinal, tagCarrierValue));
    locals.add(Local(boolTempOrdinal, boolCarrierValue));
    locals.add(Local(resultOrdinal, callerCarrierValue));
    functions.add(Function(caller.owner, moduleEntrySymbol(callerParameterCount),
                           callerCarrierValue, zc::mv(parameters), zc::mv(locals),
                           zc::mv(callerBlocks)));
  }

  // Function 1: the callee, a single block returning either the integer constant
  // or its own parameter slot.
  {
    auto calleeEntryId = LirBlockId::fromOrdinal(1);
    if (calleeEntryId == zc::none) { return zc::none; }
    zc::Vector<BasicBlock> calleeBlocks;
    zc::Vector<Local> calleeParameters;
    zc::Vector<Local> calleeLocals;
    ZC_IF_SOME(parameterId, calleeParameterId) {
      calleeParameters.add(Local(parameterId.ordinal(), calleeCarrierValue));
    }
    if (calleeReturnsParameter) {
      calleeBlocks.add(
          BasicBlock(ZC_REQUIRE_NONNULL(calleeEntryId),
                     Terminator::returnLocal(ZC_REQUIRE_NONNULL(calleeParameterId).ordinal())));
    } else {
      calleeBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(calleeEntryId),
                                  Terminator::returnInteger(ZC_REQUIRE_NONNULL(calleeConstant))));
    }
    functions.add(Function(callee.owner, zc::heapString("zom.callee"), calleeCarrierValue,
                           zc::mv(calleeParameters), zc::mv(calleeLocals), zc::mv(calleeBlocks)));
  }

  return Module(zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerIndirectCallModuleWithLeaf(
    const mir::MirFunction& caller, const mir::MirFunction& callee, const mir::MirFunction& leaf,
    const type::SemanticTypeStore& semanticTypes) {
  AggregateTypeTable aggregateTypes;
  // Leaf: a Method-sourced scalar constant-return function with one receiver
  // parameter local (the same shape lowerReceiverCallModuleWithLeaf admits).
  // The receiver is never read in the constant return.
  if (leaf.kind != mir::MirFunctionKind::Function ||
      leaf.sourceDefinitionKind != identity::DefinitionKind::Method || leaf.locals.size() != 1 ||
      leaf.blocks.size() != 1) {
    return zc::none;
  }
  const auto& leafReceiver = leaf.locals[0];
  if (leafReceiver.kind != mir::MirLocalKind::Parameter) { return zc::none; }
  auto leafCarrier = integerCarrierFor(leaf.resultType, semanticTypes);
  if (leafCarrier == zc::none) { return zc::none; }
  const auto leafCarrierValue = ZC_REQUIRE_NONNULL(leafCarrier);
  const auto& leafBlock = leaf.blocks[0];
  if (leafBlock.statements.size() != 0 ||
      leafBlock.terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& leafReturn = leafBlock.terminator.returnValue().value;
  if (leafReturn == zc::none) { return zc::none; }
  zc::Maybe<IntegerConstant> leafConstant;
  ZC_IF_SOME(value, leafReturn) {
    if (value.kind() != mir::MirOperandKind::Constant ||
        value.constantValue().type != leaf.resultType) {
      return zc::none;
    }
    const auto integer = value.constantValue().value.integerValue();
    if (integer == zc::none) { return zc::none; }
    auto bits = zeroExtendedBits(ZC_REQUIRE_NONNULL(integer), leafCarrierValue.integerWidth());
    if (bits == zc::none) { return zc::none; }
    leafConstant = IntegerConstant::from(leafCarrierValue, ZC_REQUIRE_NONNULL(bits));
  }
  if (leafConstant == zc::none) { return zc::none; }

  // Callee: a Function with one dyn-trait Parameter local and one result
  // Temporary local, two blocks (entry StorageLive + IndirectCall, continuation
  // Return). The indirect call names the interface and method DefIds that
  // identify the vtable slot.
  if (callee.kind != mir::MirFunctionKind::Function ||
      callee.sourceDefinitionKind != identity::DefinitionKind::Function ||
      callee.locals.size() != 2 || callee.blocks.size() != 2 ||
      callee.resultType != leaf.resultType) {
    return zc::none;
  }
  const auto& calleeReceiver = callee.locals[0];
  const auto& calleeResult = callee.locals[1];
  if (calleeReceiver.kind != mir::MirLocalKind::Parameter ||
      calleeResult.kind != mir::MirLocalKind::Temporary || calleeResult.type != callee.resultType) {
    return zc::none;
  }
  auto calleeCarrier = integerCarrierFor(callee.resultType, semanticTypes);
  if (calleeCarrier == zc::none) { return zc::none; }
  const auto calleeCarrierValue = ZC_REQUIRE_NONNULL(calleeCarrier);
  const auto& calleeEntry = callee.blocks[0];
  const auto* calleeCont = mir::findCallContinuation(callee, calleeEntry);
  if (calleeCont == nullptr) { return zc::none; }
  if (calleeEntry.statements.size() != 1 ||
      calleeEntry.statements[0].kind() != mir::MirStatementKind::StorageLive ||
      calleeEntry.statements[0].storageLocal() != calleeResult.id ||
      calleeEntry.terminator.kind() != mir::MirTerminatorKind::IndirectCall ||
      calleeCont->statements.size() != 0 ||
      calleeCont->terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& indirectCall = calleeEntry.terminator.indirectCallValue();
  if (indirectCall.arguments.size() != 0 ||
      indirectCall.effect.kind() != mir::MirCallEffectKind::NoActivation ||
      indirectCall.destination.local() != calleeResult.id ||
      indirectCall.destination.projections().size() != 0 ||
      indirectCall.normalTarget != calleeCont->id || indirectCall.unwindTarget != zc::none) {
    return zc::none;
  }
  if (indirectCall.receiver.kind() == mir::MirOperandKind::Constant ||
      indirectCall.receiver.place().local() != calleeReceiver.id ||
      indirectCall.receiver.place().projections().size() != 0) {
    return zc::none;
  }
  const auto& calleeContReturn = calleeCont->terminator.returnValue().value;
  if (calleeContReturn == zc::none) { return zc::none; }
  ZC_IF_SOME(value, calleeContReturn) {
    if (value.kind() == mir::MirOperandKind::Constant || value.place().local() != calleeResult.id ||
        value.place().projections().size() != 0) {
      return zc::none;
    }
  }

  // Caller: a Function with one aggregate UserLocal and one result Temporary,
  // two blocks (entry StorageLive + Assign(NominalAggregate) + StorageLive +
  // Call, continuation Return). The call passes the aggregate by value as the
  // sole argument and targets the identified callee.
  if (caller.kind != mir::MirFunctionKind::Function ||
      caller.sourceDefinitionKind != identity::DefinitionKind::Function ||
      caller.locals.size() != 2 || caller.blocks.size() != 2 ||
      caller.resultType != callee.resultType) {
    return zc::none;
  }
  const auto& callerAggregate = caller.locals[0];
  const auto& callerResult = caller.locals[1];
  if (callerAggregate.kind != mir::MirLocalKind::UserLocal ||
      callerResult.kind != mir::MirLocalKind::Temporary || callerResult.type != caller.resultType) {
    return zc::none;
  }
  auto callerCarrier = integerCarrierFor(caller.resultType, semanticTypes);
  if (callerCarrier == zc::none) { return zc::none; }
  const auto callerCarrierValue = ZC_REQUIRE_NONNULL(callerCarrier);
  const auto& callerEntry = caller.blocks[0];
  const auto* callerCont = mir::findCallContinuation(caller, callerEntry);
  if (callerCont == nullptr) { return zc::none; }
  if (callerEntry.statements.size() != 3 ||
      callerEntry.statements[0].kind() != mir::MirStatementKind::StorageLive ||
      callerEntry.statements[0].storageLocal() != callerAggregate.id ||
      callerEntry.statements[1].kind() != mir::MirStatementKind::Assign ||
      callerEntry.statements[2].kind() != mir::MirStatementKind::StorageLive ||
      callerEntry.statements[2].storageLocal() != callerResult.id ||
      callerEntry.terminator.kind() != mir::MirTerminatorKind::Call ||
      callerCont->statements.size() != 0 ||
      callerCont->terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& aggregateAssign = callerEntry.statements[1].assignmentValue();
  if (aggregateAssign.initialization != mir::MirInitializationKind::Initialize ||
      aggregateAssign.destination.local() != callerAggregate.id ||
      aggregateAssign.destination.projections().size() != 0 ||
      aggregateAssign.value.kind() != mir::MirRvalueKind::NominalAggregate) {
    return zc::none;
  }
  const auto& aggregate = aggregateAssign.value.nominalAggregateValue();
  if (aggregate.type != callerAggregate.type || aggregate.elements.size() != 1) { return zc::none; }
  const auto& aggregateElement = aggregate.elements[0];
  if (aggregateElement.operand.kind() != mir::MirOperandKind::Constant) { return zc::none; }
  auto elementCarrier =
      integerCarrierFor(aggregateElement.operand.constantValue().type, semanticTypes);
  if (elementCarrier == zc::none) { return zc::none; }
  const auto elementCarrierValue = ZC_REQUIRE_NONNULL(elementCarrier);
  auto elementConstant = lirOperandFor(aggregateElement.operand, elementCarrierValue);
  if (elementConstant == zc::none) { return zc::none; }
  const auto& mirCall = callerEntry.terminator.callValue();
  if (!mirCall.callee.isSourceFor(callee.owner) || mirCall.arguments.size() != 1 ||
      mirCall.effect.kind() != mir::MirCallEffectKind::NoActivation ||
      mirCall.destination.local() != callerResult.id ||
      mirCall.destination.projections().size() != 0 || mirCall.normalTarget != callerCont->id ||
      mirCall.unwindTarget != zc::none) {
    return zc::none;
  }
  const auto& callArgument = mirCall.arguments[0];
  if (callArgument.kind() == mir::MirOperandKind::Constant ||
      callArgument.place().local() != callerAggregate.id ||
      callArgument.place().projections().size() != 0) {
    return zc::none;
  }
  const auto& callerContReturn = callerCont->terminator.returnValue().value;
  if (callerContReturn == zc::none) { return zc::none; }
  ZC_IF_SOME(value, callerContReturn) {
    if (value.kind() == mir::MirOperandKind::Constant || value.place().local() != callerResult.id ||
        value.place().projections().size() != 0) {
      return zc::none;
    }
  }

  // Construct the aggregate carrier for the caller's Dog struct. The single
  // field's carrier is the element carrier resolved above.
  zc::Vector<AggregateField> aggregateFields;
  aggregateFields.add(AggregateField(zc::str("field0"), elementCarrierValue));
  auto aggregateCarrier = aggregateTypes.intern(zc::mv(aggregateFields));
  if (aggregateCarrier == zc::none) { return zc::none; }
  const auto aggregateCarrierValue = ZC_REQUIRE_NONNULL(aggregateCarrier);
  zc::Vector<Operand> aggregateFieldOperands;
  aggregateFieldOperands.add(zc::mv(ZC_REQUIRE_NONNULL(elementConstant)));
  auto aggregateConstant = AggregateConstant::from(aggregateTypes, aggregateCarrierValue,
                                                   zc::mv(aggregateFieldOperands));
  if (aggregateConstant == zc::none) { return zc::none; }

  const auto pointerCarrier = ValueType::pointer(0);

  auto callerEntryId = LirBlockId::fromOrdinal(1);
  auto callerContId = LirBlockId::fromOrdinal(2);
  auto calleeEntryId = LirBlockId::fromOrdinal(1);
  auto calleeContId = LirBlockId::fromOrdinal(2);
  auto leafEntryId = LirBlockId::fromOrdinal(1);
  if (callerEntryId == zc::none || callerContId == zc::none || calleeEntryId == zc::none ||
      calleeContId == zc::none || leafEntryId == zc::none) {
    return zc::none;
  }

  zc::Vector<Function> functions;

  // Function 0: the caller. The aggregate local is constructed as a constant,
  // its address is taken as the data pointer, and the vtable address is loaded.
  // The callee receives the data pointer and vtable pointer as two separate
  // pointer call arguments (the split aggregate calling convention).
  {
    constexpr uint32_t dataPtrOrdinal = 3;
    constexpr uint32_t vtablePtrOrdinal = 4;
    zc::Vector<Statement> entryStatements;
    entryStatements.add(
        Statement::assign(callerAggregate.id.ordinal(),
                          Operand::constant(zc::mv(ZC_REQUIRE_NONNULL(aggregateConstant)))));
    entryStatements.add(Statement::takeAddress(dataPtrOrdinal, callerAggregate.id.ordinal()));
    entryStatements.add(Statement::vtableAddr(vtablePtrOrdinal, /*vtableOrdinal=*/1));
    zc::Vector<Operand> arguments;
    arguments.add(Operand::localUse(dataPtrOrdinal));
    arguments.add(Operand::localUse(vtablePtrOrdinal));
    auto callTerminator = Terminator::callFunction(
        /*calleeIndex=*/1, callerResult.id.ordinal(), zc::mv(arguments),
        ZC_REQUIRE_NONNULL(callerContId));
    if (callTerminator == zc::none) { return zc::none; }
    zc::Vector<BasicBlock> callerBlocks;
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerEntryId), zc::mv(entryStatements),
                                ZC_REQUIRE_NONNULL(zc::mv(callTerminator))));
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerContId),
                                Terminator::returnLocal(callerResult.id.ordinal())));
    zc::Vector<Local> noParameters;
    zc::Vector<Local> locals;
    locals.add(Local(callerAggregate.id.ordinal(), aggregateCarrierValue));
    locals.add(Local(callerResult.id.ordinal(), callerCarrierValue));
    locals.add(Local(dataPtrOrdinal, pointerCarrier));
    locals.add(Local(vtablePtrOrdinal, pointerCarrier));
    functions.add(Function(caller.owner, zc::heapString("zom.module_init"), callerCarrierValue,
                           zc::mv(noParameters), zc::mv(locals), zc::mv(callerBlocks)));
  }

  // Function 1: the callee. The receiver parameter is lowered to a data
  // pointer; the vtable pointer is a second pointer parameter. The function
  // pointer is loaded from the vtable slot, then the indirect call passes the
  // data pointer as the sole argument.
  {
    constexpr uint32_t calleeResultOrdinal = 3;
    constexpr uint32_t fnPtrOrdinal = 4;
    zc::Vector<Statement> entryStatements;
    entryStatements.add(Statement::vtableSlotLoad(fnPtrOrdinal,
                                                  /*vtablePointerOrdinal=*/2,
                                                  /*slotIndex=*/0));
    zc::Vector<Operand> arguments;
    arguments.add(Operand::localUse(/*dataPtrOrdinal=*/1));
    zc::Vector<ValueType> parameterCarriers;
    parameterCarriers.add(pointerCarrier);
    auto indirectTerminator = Terminator::indirectCall(
        fnPtrOrdinal, calleeResultOrdinal, zc::mv(arguments), calleeCarrierValue,
        zc::mv(parameterCarriers), ZC_REQUIRE_NONNULL(calleeContId));
    if (indirectTerminator == zc::none) { return zc::none; }
    zc::Vector<BasicBlock> calleeBlocks;
    calleeBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(calleeEntryId), zc::mv(entryStatements),
                                ZC_REQUIRE_NONNULL(zc::mv(indirectTerminator))));
    calleeBlocks.add(
        BasicBlock(ZC_REQUIRE_NONNULL(calleeContId), Terminator::returnLocal(calleeResultOrdinal)));
    zc::Vector<Local> parameters;
    parameters.add(Local(/*dataPtrOrdinal=*/1, pointerCarrier));
    parameters.add(Local(/*vtablePtrOrdinal=*/2, pointerCarrier));
    zc::Vector<Local> locals;
    locals.add(Local(calleeResultOrdinal, calleeCarrierValue));
    locals.add(Local(fnPtrOrdinal, pointerCarrier));
    functions.add(Function(callee.owner, zc::heapString("zom.callee"), calleeCarrierValue,
                           zc::mv(parameters), zc::mv(locals), zc::mv(calleeBlocks)));
  }

  // Function 2: the standalone leaf, a single block returning its integer
  // constant. It calls nothing and is called by nothing; the vtable references
  // it as the method implementation.
  {
    zc::Vector<BasicBlock> leafBlocks;
    leafBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(leafEntryId),
                              Terminator::returnInteger(ZC_REQUIRE_NONNULL(leafConstant))));
    zc::Vector<Local> parameters;
    parameters.add(Local(leafReceiver.id.ordinal(), pointerCarrier));
    zc::Vector<Local> noLocals;
    functions.add(Function(leaf.owner, zc::heapString("zom.leaf"), leafCarrierValue,
                           zc::mv(parameters), zc::mv(noLocals), zc::mv(leafBlocks)));
  }

  // Vtable 1: the interface from the IndirectCall terminator, a placeholder
  // impl identity (the LLVM translator only uses functionIndices for codegen),
  // and the leaf's function index (2) as the sole method implementation.
  zc::Vector<Vtable> vtables;
  zc::Vector<uint32_t> functionIndices;
  functionIndices.add(/*leafFunctionIndex=*/2);
  vtables.add(
      Vtable(/*ordinal=*/1, indirectCall.interface, identity::ImplId{}, zc::mv(functionIndices)));

  return Module(zc::mv(aggregateTypes), zc::mv(functions), zc::mv(vtables));
}

zc::Maybe<Module> MirToLirLowering::lowerErasedAggregateCallModule(
    const mir::MirFunction& caller, const mir::MirFunction& callee, const mir::MirFunction& leaf,
    const type::SemanticTypeStore& semanticTypes) {
  AggregateTypeTable aggregateTypes;
  // Leaf: a Method-sourced scalar constant-return function with one receiver
  // parameter local (the same shape lowerIndirectCallModuleWithLeaf admits).
  // The receiver is never read in the constant return.
  if (leaf.kind != mir::MirFunctionKind::Function ||
      leaf.sourceDefinitionKind != identity::DefinitionKind::Method || leaf.locals.size() != 1 ||
      leaf.blocks.size() != 1) {
    return zc::none;
  }
  const auto& leafReceiver = leaf.locals[0];
  if (leafReceiver.kind != mir::MirLocalKind::Parameter) { return zc::none; }
  auto leafCarrier = integerCarrierFor(leaf.resultType, semanticTypes);
  if (leafCarrier == zc::none) { return zc::none; }
  const auto leafCarrierValue = ZC_REQUIRE_NONNULL(leafCarrier);
  const auto& leafBlock = leaf.blocks[0];
  if (leafBlock.statements.size() != 0 ||
      leafBlock.terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& leafReturn = leafBlock.terminator.returnValue().value;
  if (leafReturn == zc::none) { return zc::none; }
  zc::Maybe<IntegerConstant> leafConstant;
  ZC_IF_SOME(value, leafReturn) {
    if (value.kind() != mir::MirOperandKind::Constant ||
        value.constantValue().type != leaf.resultType) {
      return zc::none;
    }
    const auto integer = value.constantValue().value.integerValue();
    if (integer == zc::none) { return zc::none; }
    auto bits = zeroExtendedBits(ZC_REQUIRE_NONNULL(integer), leafCarrierValue.integerWidth());
    if (bits == zc::none) { return zc::none; }
    leafConstant = IntegerConstant::from(leafCarrierValue, ZC_REQUIRE_NONNULL(bits));
  }
  if (leafConstant == zc::none) { return zc::none; }

  // Callee: a Function with one dyn-trait Parameter local and one result
  // Temporary local, two blocks (entry StorageLive + IndirectCall, continuation
  // Return). The indirect call names the interface and method DefIds that
  // identify the vtable slot.
  if (callee.kind != mir::MirFunctionKind::Function ||
      callee.sourceDefinitionKind != identity::DefinitionKind::Function ||
      callee.locals.size() != 2 || callee.blocks.size() != 2 ||
      callee.resultType != leaf.resultType) {
    return zc::none;
  }
  const auto& calleeReceiver = callee.locals[0];
  const auto& calleeResult = callee.locals[1];
  if (calleeReceiver.kind != mir::MirLocalKind::Parameter ||
      calleeResult.kind != mir::MirLocalKind::Temporary || calleeResult.type != callee.resultType) {
    return zc::none;
  }
  auto calleeCarrier = integerCarrierFor(callee.resultType, semanticTypes);
  if (calleeCarrier == zc::none) { return zc::none; }
  const auto calleeCarrierValue = ZC_REQUIRE_NONNULL(calleeCarrier);
  const auto& calleeEntry = callee.blocks[0];
  const auto* calleeCont = mir::findCallContinuation(callee, calleeEntry);
  if (calleeCont == nullptr) { return zc::none; }
  if (calleeEntry.statements.size() != 1 ||
      calleeEntry.statements[0].kind() != mir::MirStatementKind::StorageLive ||
      calleeEntry.statements[0].storageLocal() != calleeResult.id ||
      calleeEntry.terminator.kind() != mir::MirTerminatorKind::IndirectCall ||
      calleeCont->statements.size() != 0 ||
      calleeCont->terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& indirectCall = calleeEntry.terminator.indirectCallValue();
  if (indirectCall.arguments.size() != 0 ||
      indirectCall.effect.kind() != mir::MirCallEffectKind::NoActivation ||
      indirectCall.destination.local() != calleeResult.id ||
      indirectCall.destination.projections().size() != 0 ||
      indirectCall.normalTarget != calleeCont->id || indirectCall.unwindTarget != zc::none) {
    return zc::none;
  }
  if (indirectCall.receiver.kind() == mir::MirOperandKind::Constant ||
      indirectCall.receiver.place().local() != calleeReceiver.id ||
      indirectCall.receiver.place().projections().size() != 0) {
    return zc::none;
  }
  const auto& calleeContReturn = calleeCont->terminator.returnValue().value;
  if (calleeContReturn == zc::none) { return zc::none; }
  ZC_IF_SOME(value, calleeContReturn) {
    if (value.kind() == mir::MirOperandKind::Constant || value.place().local() != calleeResult.id ||
        value.place().projections().size() != 0) {
      return zc::none;
    }
  }

  // Caller: a Function with one existential UserLocal, one concrete aggregate
  // Temporary, and one result Temporary, two blocks (entry StorageLive +
  // Assign(NominalAggregate) + StorageLive + Assign(Erase) + StorageLive +
  // Call, continuation Return). The call passes the existential by value as
  // the sole argument and targets the identified callee.
  if (caller.kind != mir::MirFunctionKind::Function ||
      caller.sourceDefinitionKind != identity::DefinitionKind::Function ||
      caller.locals.size() != 3 || caller.blocks.size() != 2 ||
      caller.resultType != callee.resultType) {
    return zc::none;
  }
  const auto& callerExistential = caller.locals[0];
  const auto& callerConcrete = caller.locals[1];
  const auto& callerResult = caller.locals[2];
  if (callerExistential.kind != mir::MirLocalKind::UserLocal ||
      callerConcrete.kind != mir::MirLocalKind::Temporary ||
      callerResult.kind != mir::MirLocalKind::Temporary || callerResult.type != caller.resultType) {
    return zc::none;
  }
  auto callerCarrier = integerCarrierFor(caller.resultType, semanticTypes);
  if (callerCarrier == zc::none) { return zc::none; }
  const auto callerCarrierValue = ZC_REQUIRE_NONNULL(callerCarrier);
  const auto& callerEntry = caller.blocks[0];
  const auto* callerCont = mir::findCallContinuation(caller, callerEntry);
  if (callerCont == nullptr) { return zc::none; }
  if (callerEntry.statements.size() != 5 ||
      callerEntry.statements[0].kind() != mir::MirStatementKind::StorageLive ||
      callerEntry.statements[0].storageLocal() != callerConcrete.id ||
      callerEntry.statements[1].kind() != mir::MirStatementKind::Assign ||
      callerEntry.statements[2].kind() != mir::MirStatementKind::StorageLive ||
      callerEntry.statements[2].storageLocal() != callerExistential.id ||
      callerEntry.statements[3].kind() != mir::MirStatementKind::Assign ||
      callerEntry.statements[4].kind() != mir::MirStatementKind::StorageLive ||
      callerEntry.statements[4].storageLocal() != callerResult.id ||
      callerEntry.terminator.kind() != mir::MirTerminatorKind::Call ||
      callerCont->statements.size() != 0 ||
      callerCont->terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& concreteAssign = callerEntry.statements[1].assignmentValue();
  if (concreteAssign.initialization != mir::MirInitializationKind::Initialize ||
      concreteAssign.destination.local() != callerConcrete.id ||
      concreteAssign.destination.projections().size() != 0 ||
      concreteAssign.value.kind() != mir::MirRvalueKind::NominalAggregate) {
    return zc::none;
  }
  const auto& aggregate = concreteAssign.value.nominalAggregateValue();
  if (aggregate.type != callerConcrete.type || aggregate.elements.size() != 1) { return zc::none; }
  const auto& aggregateElement = aggregate.elements[0];
  if (aggregateElement.operand.kind() != mir::MirOperandKind::Constant) { return zc::none; }
  auto elementCarrier =
      integerCarrierFor(aggregateElement.operand.constantValue().type, semanticTypes);
  if (elementCarrier == zc::none) { return zc::none; }
  const auto elementCarrierValue = ZC_REQUIRE_NONNULL(elementCarrier);
  auto elementConstant = lirOperandFor(aggregateElement.operand, elementCarrierValue);
  if (elementConstant == zc::none) { return zc::none; }
  const auto& eraseAssign = callerEntry.statements[3].assignmentValue();
  if (eraseAssign.initialization != mir::MirInitializationKind::Initialize ||
      eraseAssign.destination.local() != callerExistential.id ||
      eraseAssign.destination.projections().size() != 0 ||
      eraseAssign.value.kind() != mir::MirRvalueKind::Erase) {
    return zc::none;
  }
  const auto& erase = eraseAssign.value.eraseValue();
  if (erase.sourceType != callerConcrete.type || erase.targetType != callerExistential.type ||
      erase.source.kind() != mir::MirOperandKind::Move ||
      erase.source.place().local() != callerConcrete.id ||
      erase.source.place().projections().size() != 0) {
    return zc::none;
  }
  const auto& mirCall = callerEntry.terminator.callValue();
  if (!mirCall.callee.isSourceFor(callee.owner) || mirCall.arguments.size() != 1 ||
      mirCall.effect.kind() != mir::MirCallEffectKind::NoActivation ||
      mirCall.destination.local() != callerResult.id ||
      mirCall.destination.projections().size() != 0 || mirCall.normalTarget != callerCont->id ||
      mirCall.unwindTarget != zc::none) {
    return zc::none;
  }
  const auto& callArgument = mirCall.arguments[0];
  if (callArgument.kind() == mir::MirOperandKind::Constant ||
      callArgument.place().local() != callerExistential.id ||
      callArgument.place().projections().size() != 0) {
    return zc::none;
  }
  const auto& callerContReturn = callerCont->terminator.returnValue().value;
  if (callerContReturn == zc::none) { return zc::none; }
  ZC_IF_SOME(value, callerContReturn) {
    if (value.kind() == mir::MirOperandKind::Constant || value.place().local() != callerResult.id ||
        value.place().projections().size() != 0) {
      return zc::none;
    }
  }

  // Construct the aggregate carrier for the caller's Dog struct. The single
  // field's carrier is the element carrier resolved above.
  zc::Vector<AggregateField> aggregateFields;
  aggregateFields.add(AggregateField(zc::str("field0"), elementCarrierValue));
  auto aggregateCarrier = aggregateTypes.intern(zc::mv(aggregateFields));
  if (aggregateCarrier == zc::none) { return zc::none; }
  const auto aggregateCarrierValue = ZC_REQUIRE_NONNULL(aggregateCarrier);
  zc::Vector<Operand> aggregateFieldOperands;
  aggregateFieldOperands.add(zc::mv(ZC_REQUIRE_NONNULL(elementConstant)));
  auto aggregateConstant = AggregateConstant::from(aggregateTypes, aggregateCarrierValue,
                                                   zc::mv(aggregateFieldOperands));
  if (aggregateConstant == zc::none) { return zc::none; }

  // Construct the existential aggregate carrier {dataPtr, vtablePtr}.
  const auto pointerCarrier = ValueType::pointer(0);
  zc::Vector<AggregateField> existentialFields;
  existentialFields.add(AggregateField(zc::str("data"), pointerCarrier));
  existentialFields.add(AggregateField(zc::str("vtable"), pointerCarrier));
  auto existentialCarrier = aggregateTypes.intern(zc::mv(existentialFields));
  if (existentialCarrier == zc::none) { return zc::none; }
  const auto existentialCarrierValue = ZC_REQUIRE_NONNULL(existentialCarrier);

  auto callerEntryId = LirBlockId::fromOrdinal(1);
  auto callerContId = LirBlockId::fromOrdinal(2);
  auto calleeEntryId = LirBlockId::fromOrdinal(1);
  auto calleeContId = LirBlockId::fromOrdinal(2);
  auto leafEntryId = LirBlockId::fromOrdinal(1);
  if (callerEntryId == zc::none || callerContId == zc::none || calleeEntryId == zc::none ||
      calleeContId == zc::none || leafEntryId == zc::none) {
    return zc::none;
  }

  zc::Vector<Function> functions;

  // Function 0: the caller. The concrete aggregate local is constructed as a
  // constant, its address is taken as the data pointer, and the vtable address
  // is loaded. Both pointers are inserted into the existential aggregate
  // carrier, then extracted as two pointer call arguments (the split
  // aggregate calling convention).
  {
    constexpr uint32_t dataPtrOrdinal = 4;
    constexpr uint32_t vtablePtrOrdinal = 5;
    constexpr uint32_t existentialTmpOrdinal = 6;
    zc::Vector<Statement> entryStatements;
    entryStatements.add(
        Statement::assign(callerConcrete.id.ordinal(),
                          Operand::constant(zc::mv(ZC_REQUIRE_NONNULL(aggregateConstant)))));
    entryStatements.add(Statement::takeAddress(dataPtrOrdinal, callerConcrete.id.ordinal()));
    entryStatements.add(Statement::vtableAddr(vtablePtrOrdinal, /*vtableOrdinal=*/1));
    // Insert data pointer into field 0 of the existential aggregate.
    entryStatements.add(
        Statement::insertField(existentialTmpOrdinal, callerExistential.id.ordinal(),
                               /*fieldIndex=*/0, Operand::localUse(dataPtrOrdinal)));
    // Insert vtable pointer into field 1, producing the final existential.
    entryStatements.add(
        Statement::insertField(callerExistential.id.ordinal(), existentialTmpOrdinal,
                               /*fieldIndex=*/1, Operand::localUse(vtablePtrOrdinal)));
    // Extract the data and vtable pointers for the call.
    entryStatements.add(
        Statement::extractField(dataPtrOrdinal, callerExistential.id.ordinal(), /*fieldIndex=*/0));
    entryStatements.add(Statement::extractField(vtablePtrOrdinal, callerExistential.id.ordinal(),
                                                /*fieldIndex=*/1));
    zc::Vector<Operand> arguments;
    arguments.add(Operand::localUse(dataPtrOrdinal));
    arguments.add(Operand::localUse(vtablePtrOrdinal));
    auto callTerminator = Terminator::callFunction(
        /*calleeIndex=*/1, callerResult.id.ordinal(), zc::mv(arguments),
        ZC_REQUIRE_NONNULL(callerContId));
    if (callTerminator == zc::none) { return zc::none; }
    zc::Vector<BasicBlock> callerBlocks;
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerEntryId), zc::mv(entryStatements),
                                ZC_REQUIRE_NONNULL(zc::mv(callTerminator))));
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerContId),
                                Terminator::returnLocal(callerResult.id.ordinal())));
    zc::Vector<Local> noParameters;
    zc::Vector<Local> locals;
    locals.add(Local(callerExistential.id.ordinal(), existentialCarrierValue));
    locals.add(Local(callerConcrete.id.ordinal(), aggregateCarrierValue));
    locals.add(Local(callerResult.id.ordinal(), callerCarrierValue));
    locals.add(Local(dataPtrOrdinal, pointerCarrier));
    locals.add(Local(vtablePtrOrdinal, pointerCarrier));
    locals.add(Local(existentialTmpOrdinal, existentialCarrierValue));
    functions.add(Function(caller.owner, zc::heapString("zom.module_init"), callerCarrierValue,
                           zc::mv(noParameters), zc::mv(locals), zc::mv(callerBlocks)));
  }

  // Function 1: the callee. The receiver parameter is lowered to a data
  // pointer; the vtable pointer is a second pointer parameter. The function
  // pointer is loaded from the vtable slot, then the indirect call passes the
  // data pointer as the sole argument.
  {
    constexpr uint32_t calleeResultOrdinal = 3;
    constexpr uint32_t fnPtrOrdinal = 4;
    zc::Vector<Statement> entryStatements;
    entryStatements.add(Statement::vtableSlotLoad(fnPtrOrdinal,
                                                  /*vtablePointerOrdinal=*/2,
                                                  /*slotIndex=*/0));
    zc::Vector<Operand> arguments;
    arguments.add(Operand::localUse(/*dataPtrOrdinal=*/1));
    zc::Vector<ValueType> parameterCarriers;
    parameterCarriers.add(pointerCarrier);
    auto indirectTerminator = Terminator::indirectCall(
        fnPtrOrdinal, calleeResultOrdinal, zc::mv(arguments), calleeCarrierValue,
        zc::mv(parameterCarriers), ZC_REQUIRE_NONNULL(calleeContId));
    if (indirectTerminator == zc::none) { return zc::none; }
    zc::Vector<BasicBlock> calleeBlocks;
    calleeBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(calleeEntryId), zc::mv(entryStatements),
                                ZC_REQUIRE_NONNULL(zc::mv(indirectTerminator))));
    calleeBlocks.add(
        BasicBlock(ZC_REQUIRE_NONNULL(calleeContId), Terminator::returnLocal(calleeResultOrdinal)));
    zc::Vector<Local> parameters;
    parameters.add(Local(/*dataPtrOrdinal=*/1, pointerCarrier));
    parameters.add(Local(/*vtablePtrOrdinal=*/2, pointerCarrier));
    zc::Vector<Local> locals;
    locals.add(Local(calleeResultOrdinal, calleeCarrierValue));
    locals.add(Local(fnPtrOrdinal, pointerCarrier));
    functions.add(Function(callee.owner, zc::heapString("zom.callee"), calleeCarrierValue,
                           zc::mv(parameters), zc::mv(locals), zc::mv(calleeBlocks)));
  }

  // Function 2: the standalone leaf, a single block returning its integer
  // constant. It calls nothing and is called by nothing; the vtable references
  // it as the method implementation.
  {
    zc::Vector<BasicBlock> leafBlocks;
    leafBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(leafEntryId),
                              Terminator::returnInteger(ZC_REQUIRE_NONNULL(leafConstant))));
    zc::Vector<Local> parameters;
    parameters.add(Local(leafReceiver.id.ordinal(), pointerCarrier));
    zc::Vector<Local> noLocals;
    functions.add(Function(leaf.owner, zc::heapString("zom.leaf"), leafCarrierValue,
                           zc::mv(parameters), zc::mv(noLocals), zc::mv(leafBlocks)));
  }

  // Vtable 1: the interface from the IndirectCall terminator, a placeholder
  // impl identity (the LLVM translator only uses functionIndices for codegen),
  // and the leaf's function index (2) as the sole method implementation.
  zc::Vector<Vtable> vtables;
  zc::Vector<uint32_t> functionIndices;
  functionIndices.add(/*leafFunctionIndex=*/2);
  vtables.add(
      Vtable(/*ordinal=*/1, indirectCall.interface, identity::ImplId{}, zc::mv(functionIndices)));

  return Module(zc::mv(aggregateTypes), zc::mv(functions), zc::mv(vtables));
}

zc::Maybe<Module> MirToLirLowering::lowerExistentialCallResultModule(
    const mir::MirFunction& caller, const mir::MirFunction& existentialCallee,
    const mir::MirFunction& indirectCallee, const mir::MirFunction& leaf,
    const type::SemanticTypeStore& semanticTypes) {
  AggregateTypeTable aggregateTypes;
  // Leaf: a Method-sourced scalar constant-return function with one receiver
  // parameter local. The receiver is never read in the constant return.
  if (leaf.kind != mir::MirFunctionKind::Function ||
      leaf.sourceDefinitionKind != identity::DefinitionKind::Method || leaf.locals.size() != 1 ||
      leaf.blocks.size() != 1) {
    return zc::none;
  }
  const auto& leafReceiver = leaf.locals[0];
  if (leafReceiver.kind != mir::MirLocalKind::Parameter) { return zc::none; }
  auto leafCarrier = integerCarrierFor(leaf.resultType, semanticTypes);
  if (leafCarrier == zc::none) { return zc::none; }
  const auto leafCarrierValue = ZC_REQUIRE_NONNULL(leafCarrier);
  const auto& leafBlock = leaf.blocks[0];
  if (leafBlock.statements.size() != 0 ||
      leafBlock.terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& leafReturn = leafBlock.terminator.returnValue().value;
  if (leafReturn == zc::none) { return zc::none; }
  zc::Maybe<IntegerConstant> leafConstant;
  ZC_IF_SOME(value, leafReturn) {
    if (value.kind() != mir::MirOperandKind::Constant ||
        value.constantValue().type != leaf.resultType) {
      return zc::none;
    }
    const auto integer = value.constantValue().value.integerValue();
    if (integer == zc::none) { return zc::none; }
    auto bits = zeroExtendedBits(ZC_REQUIRE_NONNULL(integer), leafCarrierValue.integerWidth());
    if (bits == zc::none) { return zc::none; }
    leafConstant = IntegerConstant::from(leafCarrierValue, ZC_REQUIRE_NONNULL(bits));
  }
  if (leafConstant == zc::none) { return zc::none; }

  // Indirect callee: a Function with one dyn-trait Parameter local and one
  // result Temporary local, two blocks (entry StorageLive + IndirectCall,
  // continuation Return). The indirect call names the interface and method
  // DefIds that identify the vtable slot.
  if (indirectCallee.kind != mir::MirFunctionKind::Function ||
      indirectCallee.sourceDefinitionKind != identity::DefinitionKind::Function ||
      indirectCallee.locals.size() != 2 || indirectCallee.blocks.size() != 2 ||
      indirectCallee.resultType != leaf.resultType) {
    return zc::none;
  }
  const auto& calleeReceiver = indirectCallee.locals[0];
  const auto& calleeResult = indirectCallee.locals[1];
  if (calleeReceiver.kind != mir::MirLocalKind::Parameter ||
      calleeResult.kind != mir::MirLocalKind::Temporary ||
      calleeResult.type != indirectCallee.resultType) {
    return zc::none;
  }
  auto calleeCarrier = integerCarrierFor(indirectCallee.resultType, semanticTypes);
  if (calleeCarrier == zc::none) { return zc::none; }
  const auto calleeCarrierValue = ZC_REQUIRE_NONNULL(calleeCarrier);
  const auto& calleeEntry = indirectCallee.blocks[0];
  const auto* calleeCont = mir::findCallContinuation(indirectCallee, calleeEntry);
  if (calleeCont == nullptr) { return zc::none; }
  if (calleeEntry.statements.size() != 1 ||
      calleeEntry.statements[0].kind() != mir::MirStatementKind::StorageLive ||
      calleeEntry.statements[0].storageLocal() != calleeResult.id ||
      calleeEntry.terminator.kind() != mir::MirTerminatorKind::IndirectCall ||
      calleeCont->statements.size() != 0 ||
      calleeCont->terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& indirectCall = calleeEntry.terminator.indirectCallValue();
  if (indirectCall.arguments.size() != 0 ||
      indirectCall.effect.kind() != mir::MirCallEffectKind::NoActivation ||
      indirectCall.destination.local() != calleeResult.id ||
      indirectCall.destination.projections().size() != 0 ||
      indirectCall.normalTarget != calleeCont->id || indirectCall.unwindTarget != zc::none) {
    return zc::none;
  }
  if (indirectCall.receiver.kind() == mir::MirOperandKind::Constant ||
      indirectCall.receiver.place().local() != calleeReceiver.id ||
      indirectCall.receiver.place().projections().size() != 0) {
    return zc::none;
  }
  const auto& calleeContReturn = calleeCont->terminator.returnValue().value;
  if (calleeContReturn == zc::none) { return zc::none; }
  ZC_IF_SOME(value, calleeContReturn) {
    if (value.kind() == mir::MirOperandKind::Constant || value.place().local() != calleeResult.id ||
        value.place().projections().size() != 0) {
      return zc::none;
    }
  }

  // Existential callee: a Function with two Temporary locals (concrete
  // aggregate and existential result), one block (StorageLive + Assign
  // aggregate + StorageLive + Assign erase, terminator Return). The concrete
  // aggregate is promoted to a module-level global so the returned data
  // pointer outlives the call.
  if (existentialCallee.kind != mir::MirFunctionKind::Function ||
      existentialCallee.sourceDefinitionKind != identity::DefinitionKind::Function ||
      existentialCallee.sourceScopes.size() != 1 || existentialCallee.locals.size() != 2 ||
      existentialCallee.blocks.size() != 1) {
    return zc::none;
  }
  const auto& concreteLocal = existentialCallee.locals[0];
  const auto& existentialResultLocal = existentialCallee.locals[1];
  if (concreteLocal.kind != mir::MirLocalKind::Temporary ||
      existentialResultLocal.kind != mir::MirLocalKind::Temporary) {
    return zc::none;
  }
  const auto& existentialBlock = existentialCallee.blocks[0];
  if (existentialBlock.statements.size() != 4 ||
      existentialBlock.statements[0].kind() != mir::MirStatementKind::StorageLive ||
      existentialBlock.statements[0].storageLocal() != concreteLocal.id ||
      existentialBlock.statements[1].kind() != mir::MirStatementKind::Assign ||
      existentialBlock.statements[2].kind() != mir::MirStatementKind::StorageLive ||
      existentialBlock.statements[2].storageLocal() != existentialResultLocal.id ||
      existentialBlock.statements[3].kind() != mir::MirStatementKind::Assign ||
      existentialBlock.terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& aggregateAssign = existentialBlock.statements[1].assignmentValue();
  if (aggregateAssign.destination.local() != concreteLocal.id ||
      aggregateAssign.destination.projections().size() != 0 ||
      aggregateAssign.value.kind() != mir::MirRvalueKind::NominalAggregate) {
    return zc::none;
  }
  const auto& aggregate = aggregateAssign.value.nominalAggregateValue();
  if (aggregate.type != concreteLocal.type || aggregate.elements.size() != 1) { return zc::none; }
  const auto& aggregateElement = aggregate.elements[0];
  if (aggregateElement.operand.kind() != mir::MirOperandKind::Constant) { return zc::none; }
  auto elementCarrier =
      integerCarrierFor(aggregateElement.operand.constantValue().type, semanticTypes);
  if (elementCarrier == zc::none) { return zc::none; }
  const auto elementCarrierValue = ZC_REQUIRE_NONNULL(elementCarrier);
  auto elementConstant = lirOperandFor(aggregateElement.operand, elementCarrierValue);
  if (elementConstant == zc::none) { return zc::none; }
  const auto& eraseAssign = existentialBlock.statements[3].assignmentValue();
  if (eraseAssign.destination.local() != existentialResultLocal.id ||
      eraseAssign.destination.projections().size() != 0 ||
      eraseAssign.value.kind() != mir::MirRvalueKind::Erase) {
    return zc::none;
  }
  const auto& erase = eraseAssign.value.eraseValue();
  if (erase.sourceType != concreteLocal.type || erase.targetType != existentialResultLocal.type ||
      erase.source.kind() != mir::MirOperandKind::Move ||
      erase.source.place().local() != concreteLocal.id ||
      erase.source.place().projections().size() != 0) {
    return zc::none;
  }
  const auto& existentialReturnValue = existentialBlock.terminator.returnValue().value;
  if (existentialReturnValue == zc::none) { return zc::none; }
  ZC_IF_SOME(value, existentialReturnValue) {
    if (value.kind() == mir::MirOperandKind::Constant ||
        value.place().local() != existentialResultLocal.id ||
        value.place().projections().size() != 0) {
      return zc::none;
    }
  }

  // Caller: a Function with one existential UserLocal and one result
  // Temporary, three blocks. Block 1 calls the existential callee into the
  // existential user local. Block 2 extracts the fat-pointer fields and
  // passes them as two pointer arguments to the indirect callee, storing the
  // scalar result. Block 3 returns the result.
  if (caller.kind != mir::MirFunctionKind::Function ||
      caller.sourceDefinitionKind != identity::DefinitionKind::Function ||
      caller.locals.size() != 2 || caller.blocks.size() != 3 ||
      caller.resultType != indirectCallee.resultType) {
    return zc::none;
  }
  const auto& callerExistential = caller.locals[0];
  const auto& callerResult = caller.locals[1];
  if (callerExistential.kind != mir::MirLocalKind::UserLocal ||
      callerResult.kind != mir::MirLocalKind::Temporary || callerResult.type != caller.resultType) {
    return zc::none;
  }
  auto callerCarrier = integerCarrierFor(caller.resultType, semanticTypes);
  if (callerCarrier == zc::none) { return zc::none; }
  const auto callerCarrierValue = ZC_REQUIRE_NONNULL(callerCarrier);
  const auto& callerEntry = caller.blocks[0];
  const auto* callerMid = mir::findCallContinuation(caller, callerEntry);
  if (callerMid == nullptr) { return zc::none; }
  const auto* callerCont = mir::findCallContinuation(caller, *callerMid);
  if (callerCont == nullptr) { return zc::none; }
  if (callerEntry.statements.size() != 1 ||
      callerEntry.statements[0].kind() != mir::MirStatementKind::StorageLive ||
      callerEntry.statements[0].storageLocal() != callerExistential.id ||
      callerEntry.terminator.kind() != mir::MirTerminatorKind::Call ||
      callerMid->statements.size() != 1 ||
      callerMid->statements[0].kind() != mir::MirStatementKind::StorageLive ||
      callerMid->statements[0].storageLocal() != callerResult.id ||
      callerMid->terminator.kind() != mir::MirTerminatorKind::Call ||
      callerCont->statements.size() != 0 ||
      callerCont->terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& initCall = callerEntry.terminator.callValue();
  if (!initCall.callee.isSourceFor(existentialCallee.owner) || initCall.arguments.size() != 0 ||
      initCall.effect.kind() != mir::MirCallEffectKind::NoActivation ||
      initCall.destination.local() != callerExistential.id ||
      initCall.destination.projections().size() != 0 || initCall.normalTarget != callerMid->id ||
      initCall.unwindTarget != zc::none) {
    return zc::none;
  }
  const auto& returnCall = callerMid->terminator.callValue();
  if (!returnCall.callee.isSourceFor(indirectCallee.owner) || returnCall.arguments.size() != 1 ||
      returnCall.effect.kind() != mir::MirCallEffectKind::NoActivation ||
      returnCall.destination.local() != callerResult.id ||
      returnCall.destination.projections().size() != 0 ||
      returnCall.normalTarget != callerCont->id || returnCall.unwindTarget != zc::none) {
    return zc::none;
  }
  const auto& callArgument = returnCall.arguments[0];
  if (callArgument.kind() == mir::MirOperandKind::Constant ||
      callArgument.place().local() != callerExistential.id ||
      callArgument.place().projections().size() != 0) {
    return zc::none;
  }
  const auto& callerContReturn = callerCont->terminator.returnValue().value;
  if (callerContReturn == zc::none) { return zc::none; }
  ZC_IF_SOME(value, callerContReturn) {
    if (value.kind() == mir::MirOperandKind::Constant || value.place().local() != callerResult.id ||
        value.place().projections().size() != 0) {
      return zc::none;
    }
  }

  // Construct the aggregate carrier for the existential callee's concrete
  // struct. The single field's carrier is the element carrier resolved above.
  zc::Vector<AggregateField> aggregateFields;
  aggregateFields.add(AggregateField(zc::str("field0"), elementCarrierValue));
  auto aggregateCarrier = aggregateTypes.intern(zc::mv(aggregateFields));
  if (aggregateCarrier == zc::none) { return zc::none; }
  const auto aggregateCarrierValue = ZC_REQUIRE_NONNULL(aggregateCarrier);
  zc::Vector<Operand> aggregateFieldOperands;
  aggregateFieldOperands.add(zc::mv(ZC_REQUIRE_NONNULL(elementConstant)));
  auto aggregateConstant = AggregateConstant::from(aggregateTypes, aggregateCarrierValue,
                                                   zc::mv(aggregateFieldOperands));
  if (aggregateConstant == zc::none) { return zc::none; }

  // Construct the existential aggregate carrier {dataPtr, vtablePtr}.
  const auto pointerCarrier = ValueType::pointer(0);
  zc::Vector<AggregateField> existentialFields;
  existentialFields.add(AggregateField(zc::str("data"), pointerCarrier));
  existentialFields.add(AggregateField(zc::str("vtable"), pointerCarrier));
  auto existentialCarrier = aggregateTypes.intern(zc::mv(existentialFields));
  if (existentialCarrier == zc::none) { return zc::none; }
  const auto existentialCarrierValue = ZC_REQUIRE_NONNULL(existentialCarrier);

  auto callerEntryId = LirBlockId::fromOrdinal(1);
  auto callerMidId = LirBlockId::fromOrdinal(2);
  auto callerContId = LirBlockId::fromOrdinal(3);
  auto calleeEntryId = LirBlockId::fromOrdinal(1);
  auto calleeContId = LirBlockId::fromOrdinal(2);
  auto existentialEntryId = LirBlockId::fromOrdinal(1);
  auto leafEntryId = LirBlockId::fromOrdinal(1);
  if (callerEntryId == zc::none || callerMidId == zc::none || callerContId == zc::none ||
      calleeEntryId == zc::none || calleeContId == zc::none || existentialEntryId == zc::none ||
      leafEntryId == zc::none) {
    return zc::none;
  }

  zc::Vector<Function> functions;

  // Function 0: the caller. Block 1 calls the existential callee (function 1)
  // and stores the fat-pointer result into the existential user local. Block 2
  // extracts the data and vtable pointers and passes them as two pointer
  // arguments to the indirect callee (function 2), storing the scalar result.
  // Block 3 returns the result.
  {
    constexpr uint32_t dataPtrOrdinal = 3;
    constexpr uint32_t vtablePtrOrdinal = 4;
    zc::Vector<Statement> midStatements;
    midStatements.add(
        Statement::extractField(dataPtrOrdinal, callerExistential.id.ordinal(), /*fieldIndex=*/0));
    midStatements.add(Statement::extractField(vtablePtrOrdinal, callerExistential.id.ordinal(),
                                              /*fieldIndex=*/1));
    zc::Vector<Operand> arguments;
    arguments.add(Operand::localUse(dataPtrOrdinal));
    arguments.add(Operand::localUse(vtablePtrOrdinal));
    auto returnCallTerminator = Terminator::callFunction(
        /*calleeIndex=*/2, callerResult.id.ordinal(), zc::mv(arguments),
        ZC_REQUIRE_NONNULL(callerContId));
    if (returnCallTerminator == zc::none) { return zc::none; }
    auto initCallTerminator = Terminator::callFunction(
        /*calleeIndex=*/1, callerExistential.id.ordinal(), zc::Vector<Operand>{},
        ZC_REQUIRE_NONNULL(callerMidId));
    if (initCallTerminator == zc::none) { return zc::none; }
    zc::Vector<BasicBlock> callerBlocks;
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerEntryId),
                                ZC_REQUIRE_NONNULL(zc::mv(initCallTerminator))));
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerMidId), zc::mv(midStatements),
                                ZC_REQUIRE_NONNULL(zc::mv(returnCallTerminator))));
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerContId),
                                Terminator::returnLocal(callerResult.id.ordinal())));
    zc::Vector<Local> noParameters;
    zc::Vector<Local> locals;
    locals.add(Local(callerExistential.id.ordinal(), existentialCarrierValue));
    locals.add(Local(callerResult.id.ordinal(), callerCarrierValue));
    locals.add(Local(dataPtrOrdinal, pointerCarrier));
    locals.add(Local(vtablePtrOrdinal, pointerCarrier));
    functions.add(Function(caller.owner, zc::heapString("zom.module_init"), callerCarrierValue,
                           zc::mv(noParameters), zc::mv(locals), zc::mv(callerBlocks)));
  }

  // Function 1: the existential callee. The concrete aggregate is promoted to
  // a module-level global constant; the returned data pointer is its address.
  // The vtable address is loaded from vtable 1. Two InsertField statements
  // build the fat pointer, which is returned by value.
  {
    constexpr uint32_t existentialOrdinal = 1;
    constexpr uint32_t dataPtrOrdinal = 2;
    constexpr uint32_t vtablePtrOrdinal = 3;
    constexpr uint32_t existentialTmpOrdinal = 4;
    zc::Vector<Statement> statements;
    statements.add(Statement::globalAddr(dataPtrOrdinal, /*globalOrdinal=*/1));
    statements.add(Statement::vtableAddr(vtablePtrOrdinal, /*vtableOrdinal=*/1));
    statements.add(Statement::insertField(existentialTmpOrdinal, existentialOrdinal,
                                          /*fieldIndex=*/0, Operand::localUse(dataPtrOrdinal)));
    statements.add(Statement::insertField(existentialOrdinal, existentialTmpOrdinal,
                                          /*fieldIndex=*/1, Operand::localUse(vtablePtrOrdinal)));
    zc::Vector<BasicBlock> blocks;
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(existentialEntryId), zc::mv(statements),
                          Terminator::returnLocal(existentialOrdinal)));
    zc::Vector<Local> locals;
    locals.add(Local(existentialOrdinal, existentialCarrierValue));
    locals.add(Local(dataPtrOrdinal, pointerCarrier));
    locals.add(Local(vtablePtrOrdinal, pointerCarrier));
    locals.add(Local(existentialTmpOrdinal, existentialCarrierValue));
    zc::Vector<Local> noParameters;
    functions.add(Function(existentialCallee.owner, zc::heapString("zom.existential_callee"),
                           existentialCarrierValue, zc::mv(noParameters), zc::mv(locals),
                           zc::mv(blocks)));
  }

  // Function 2: the indirect callee. The receiver parameter is lowered to a
  // data pointer; the vtable pointer is a second pointer parameter. The
  // function pointer is loaded from the vtable slot, then the indirect call
  // passes the data pointer as the sole argument.
  {
    constexpr uint32_t calleeResultOrdinal = 3;
    constexpr uint32_t fnPtrOrdinal = 4;
    zc::Vector<Statement> entryStatements;
    entryStatements.add(Statement::vtableSlotLoad(fnPtrOrdinal,
                                                  /*vtablePointerOrdinal=*/2,
                                                  /*slotIndex=*/0));
    zc::Vector<Operand> arguments;
    arguments.add(Operand::localUse(/*dataPtrOrdinal=*/1));
    zc::Vector<ValueType> parameterCarriers;
    parameterCarriers.add(pointerCarrier);
    auto indirectTerminator = Terminator::indirectCall(
        fnPtrOrdinal, calleeResultOrdinal, zc::mv(arguments), calleeCarrierValue,
        zc::mv(parameterCarriers), ZC_REQUIRE_NONNULL(calleeContId));
    if (indirectTerminator == zc::none) { return zc::none; }
    zc::Vector<BasicBlock> calleeBlocks;
    calleeBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(calleeEntryId), zc::mv(entryStatements),
                                ZC_REQUIRE_NONNULL(zc::mv(indirectTerminator))));
    calleeBlocks.add(
        BasicBlock(ZC_REQUIRE_NONNULL(calleeContId), Terminator::returnLocal(calleeResultOrdinal)));
    zc::Vector<Local> parameters;
    parameters.add(Local(/*dataPtrOrdinal=*/1, pointerCarrier));
    parameters.add(Local(/*vtablePtrOrdinal=*/2, pointerCarrier));
    zc::Vector<Local> locals;
    locals.add(Local(calleeResultOrdinal, calleeCarrierValue));
    locals.add(Local(fnPtrOrdinal, pointerCarrier));
    functions.add(Function(indirectCallee.owner, zc::heapString("zom.callee"), calleeCarrierValue,
                           zc::mv(parameters), zc::mv(locals), zc::mv(calleeBlocks)));
  }

  // Function 3: the standalone leaf, a single block returning its integer
  // constant. The vtable references it as the method implementation.
  {
    zc::Vector<BasicBlock> leafBlocks;
    leafBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(leafEntryId),
                              Terminator::returnInteger(ZC_REQUIRE_NONNULL(leafConstant))));
    zc::Vector<Local> parameters;
    parameters.add(Local(leafReceiver.id.ordinal(), pointerCarrier));
    zc::Vector<Local> noLocals;
    functions.add(Function(leaf.owner, zc::heapString("zom.leaf"), leafCarrierValue,
                           zc::mv(parameters), zc::mv(noLocals), zc::mv(leafBlocks)));
  }

  // Vtable 1: the interface from the IndirectCall terminator, a placeholder
  // impl identity, and the leaf's function index (3) as the sole method.
  zc::Vector<Vtable> vtables;
  zc::Vector<uint32_t> functionIndices;
  functionIndices.add(/*leafFunctionIndex=*/3);
  vtables.add(
      Vtable(/*ordinal=*/1, indirectCall.interface, identity::ImplId{}, zc::mv(functionIndices)));

  // Global 1: the concrete aggregate constant, promoted to module level so the
  // returned data pointer does not dangle after the existential callee returns.
  zc::Vector<GlobalData> globals;
  globals.add(GlobalData(/*ordinal=*/1, zc::mv(ZC_REQUIRE_NONNULL(aggregateConstant))));

  return Module(zc::mv(aggregateTypes), zc::mv(functions), zc::mv(vtables), zc::mv(globals));
}

zc::Maybe<Module> MirToLirLowering::lowerExistentialReturn(
    const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes) {
  AggregateTypeTable aggregateTypes;
  // Admit only the verified existential-return shape. We re-check the
  // structural facts here so lowering is total over its declared input and
  // fail-closed otherwise.
  if (function.kind != mir::MirFunctionKind::Function ||
      function.sourceDefinitionKind != identity::DefinitionKind::Function ||
      function.sourceScopes.size() != 1 || function.locals.size() != 2 ||
      function.blocks.size() != 1) {
    return zc::none;
  }
  const auto& concreteLocal = function.locals[0];
  const auto& resultLocal = function.locals[1];
  if (concreteLocal.kind != mir::MirLocalKind::Temporary ||
      resultLocal.kind != mir::MirLocalKind::Temporary) {
    return zc::none;
  }
  const auto& block = function.blocks[0];
  if (block.statements.size() != 4 ||
      block.statements[0].kind() != mir::MirStatementKind::StorageLive ||
      block.statements[0].storageLocal() != concreteLocal.id ||
      block.statements[1].kind() != mir::MirStatementKind::Assign ||
      block.statements[2].kind() != mir::MirStatementKind::StorageLive ||
      block.statements[2].storageLocal() != resultLocal.id ||
      block.statements[3].kind() != mir::MirStatementKind::Assign ||
      block.terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }

  // Statement 1: concrete aggregate construction into the temporary.
  const auto& aggregateAssign = block.statements[1].assignmentValue();
  if (aggregateAssign.destination.local() != concreteLocal.id ||
      aggregateAssign.destination.projections().size() != 0 ||
      aggregateAssign.value.kind() != mir::MirRvalueKind::NominalAggregate) {
    return zc::none;
  }
  const auto& aggregate = aggregateAssign.value.nominalAggregateValue();
  if (aggregate.type != concreteLocal.type || aggregate.elements.size() != 1) { return zc::none; }
  const auto& element = aggregate.elements[0];
  if (element.operand.kind() != mir::MirOperandKind::Constant) { return zc::none; }
  auto elementCarrier = integerCarrierFor(element.operand.constantValue().type, semanticTypes);
  if (elementCarrier == zc::none) { return zc::none; }
  const auto elementCarrierValue = ZC_REQUIRE_NONNULL(elementCarrier);
  auto elementConstant = lirOperandFor(element.operand, elementCarrierValue);
  if (elementConstant == zc::none) { return zc::none; }

  // Statement 3: erase the concrete temporary into the existential result.
  const auto& eraseAssign = block.statements[3].assignmentValue();
  if (eraseAssign.destination.local() != resultLocal.id ||
      eraseAssign.destination.projections().size() != 0 ||
      eraseAssign.value.kind() != mir::MirRvalueKind::Erase) {
    return zc::none;
  }
  const auto& erase = eraseAssign.value.eraseValue();
  if (erase.sourceType != concreteLocal.type || erase.targetType != resultLocal.type ||
      erase.source.kind() != mir::MirOperandKind::Move ||
      erase.source.place().local() != concreteLocal.id ||
      erase.source.place().projections().size() != 0) {
    return zc::none;
  }

  // Terminator: return the existential result (a place-use with no projections).
  const auto& returnValue = block.terminator.returnValue().value;
  if (returnValue == zc::none) { return zc::none; }
  ZC_IF_SOME(value, returnValue) {
    if (value.kind() == mir::MirOperandKind::Constant || value.place().local() != resultLocal.id ||
        value.place().projections().size() != 0) {
      return zc::none;
    }
  }

  // Construct the aggregate carrier for the concrete struct. The single field's
  // carrier is the element carrier resolved above.
  zc::Vector<AggregateField> aggregateFields;
  aggregateFields.add(AggregateField(zc::str("field0"), elementCarrierValue));
  auto aggregateCarrier = aggregateTypes.intern(zc::mv(aggregateFields));
  if (aggregateCarrier == zc::none) { return zc::none; }
  const auto aggregateCarrierValue = ZC_REQUIRE_NONNULL(aggregateCarrier);
  zc::Vector<Operand> aggregateFieldOperands;
  aggregateFieldOperands.add(zc::mv(ZC_REQUIRE_NONNULL(elementConstant)));
  auto aggregateConstant = AggregateConstant::from(aggregateTypes, aggregateCarrierValue,
                                                   zc::mv(aggregateFieldOperands));
  if (aggregateConstant == zc::none) { return zc::none; }

  // Construct the existential aggregate carrier {dataPtr, vtablePtr}.
  const auto pointerCarrier = ValueType::pointer(0);
  zc::Vector<AggregateField> existentialFields;
  existentialFields.add(AggregateField(zc::str("data"), pointerCarrier));
  existentialFields.add(AggregateField(zc::str("vtable"), pointerCarrier));
  auto existentialCarrier = aggregateTypes.intern(zc::mv(existentialFields));
  if (existentialCarrier == zc::none) { return zc::none; }
  const auto existentialCarrierValue = ZC_REQUIRE_NONNULL(existentialCarrier);

  // The concrete MIR local (ordinal 1) is not declared in LIR: the concrete
  // aggregate is promoted to a module-level global constant so the returned
  // data pointer outlives the function call. The existential result local is
  // renumbered to LIR ordinal 1 to keep body-local slots dense.
  constexpr uint32_t existentialOrdinal = 1;
  constexpr uint32_t dataPtrOrdinal = 2;
  constexpr uint32_t vtablePtrOrdinal = 3;
  constexpr uint32_t existentialTmpOrdinal = 4;

  auto entryId = LirBlockId::fromOrdinal(1);
  if (entryId == zc::none) { return zc::none; }

  zc::Vector<Statement> statements;
  statements.add(Statement::globalAddr(dataPtrOrdinal, /*globalOrdinal=*/1));
  statements.add(Statement::vtableAddr(vtablePtrOrdinal, /*vtableOrdinal=*/1));
  statements.add(Statement::insertField(existentialTmpOrdinal, existentialOrdinal,
                                        /*fieldIndex=*/0, Operand::localUse(dataPtrOrdinal)));
  statements.add(Statement::insertField(existentialOrdinal, existentialTmpOrdinal,
                                        /*fieldIndex=*/1, Operand::localUse(vtablePtrOrdinal)));

  zc::Vector<BasicBlock> blocks;
  blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(entryId), zc::mv(statements),
                        Terminator::returnLocal(existentialOrdinal)));

  zc::Vector<Local> locals;
  locals.add(Local(existentialOrdinal, existentialCarrierValue));
  locals.add(Local(dataPtrOrdinal, pointerCarrier));
  locals.add(Local(vtablePtrOrdinal, pointerCarrier));
  locals.add(Local(existentialTmpOrdinal, existentialCarrierValue));

  zc::Vector<Function> functions;
  zc::Vector<Local> noParameters;
  functions.add(Function(function.owner, zc::heapString("zom.existential_return"),
                         existentialCarrierValue, zc::mv(noParameters), zc::mv(locals),
                         zc::mv(blocks)));

  // Vtable 1: the existential's trait vtable. The impl method is not in this
  // single-function module, so the vtable carries no function indices; the
  // LLVM translator emits it as an empty private constant array. The MIR Erase
  // rvalue does not carry the interface/impl identities, so placeholders are
  // used; the LLVM translator only reads function indices for codegen.
  zc::Vector<Vtable> vtables;
  zc::Vector<uint32_t> functionIndices;
  vtables.add(
      Vtable(/*ordinal=*/1, identity::DefId{}, identity::ImplId{}, zc::mv(functionIndices)));

  // Global 1: the concrete aggregate constant, promoted to module level so the
  // returned data pointer does not dangle after the function returns.
  zc::Vector<GlobalData> globals;
  globals.add(GlobalData(/*ordinal=*/1, zc::mv(ZC_REQUIRE_NONNULL(aggregateConstant))));

  return Module(zc::mv(aggregateTypes), zc::mv(functions), zc::mv(vtables), zc::mv(globals));
}

zc::Maybe<Module> MirToLirLowering::lowerDynFieldAggregateReturn(
    const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes) {
  AggregateTypeTable aggregateTypes;
  // Admit only the verified dyn-field aggregate return shape. We re-check the
  // structural facts here so lowering is total over its declared input and
  // fail-closed otherwise.
  if (function.kind != mir::MirFunctionKind::Function ||
      function.sourceDefinitionKind != identity::DefinitionKind::Function ||
      function.sourceScopes.size() != 1 || function.blocks.size() != 1) {
    return zc::none;
  }
  // Locals: 2 per erased field (concrete + existential) plus the result.
  if (function.locals.size() < 3 || (function.locals.size() - 1) % 2 != 0) { return zc::none; }
  const size_t erasedCount = (function.locals.size() - 1) / 2;
  const auto& block = function.blocks[0];
  if (block.statements.size() != 4 * erasedCount + 2) { return zc::none; }

  // Validate and extract each erased field's concrete aggregate.
  struct ErasedFieldInfo {
    identity::SemanticTypeId concreteType;
    identity::SemanticTypeId existentialType;
    identity::DefId concreteDefinition;
    zc::Vector<ValueType> concreteFieldCarriers;
    zc::Vector<Operand> concreteFieldOperands;
  };
  zc::Vector<ErasedFieldInfo> erasedFields;

  size_t localIdx = 0;
  size_t stmtIdx = 0;
  for (size_t i = 0; i < erasedCount; ++i) {
    const auto& concreteLocal = function.locals[localIdx];
    const auto& existentialLocal = function.locals[localIdx + 1];
    if (concreteLocal.kind != mir::MirLocalKind::Temporary ||
        existentialLocal.kind != mir::MirLocalKind::Temporary) {
      return zc::none;
    }
    // Statement: StorageLive(concreteLocal).
    if (block.statements[stmtIdx].kind() != mir::MirStatementKind::StorageLive ||
        block.statements[stmtIdx].storageLocal() != concreteLocal.id) {
      return zc::none;
    }
    // Statement: Assign(concreteLocal = NominalAggregate(...)).
    const auto& concreteAssign = block.statements[stmtIdx + 1].assignmentValue();
    if (block.statements[stmtIdx + 1].kind() != mir::MirStatementKind::Assign ||
        concreteAssign.destination.local() != concreteLocal.id ||
        concreteAssign.destination.projections().size() != 0 ||
        concreteAssign.value.kind() != mir::MirRvalueKind::NominalAggregate) {
      return zc::none;
    }
    const auto& innerAggregate = concreteAssign.value.nominalAggregateValue();
    if (innerAggregate.type != concreteLocal.type || innerAggregate.elements.size() == 0) {
      return zc::none;
    }
    // Build the concrete aggregate carrier and constant operands.
    ErasedFieldInfo info;
    info.concreteType = concreteLocal.type;
    info.existentialType = existentialLocal.type;
    info.concreteDefinition = innerAggregate.definition;
    zc::Vector<AggregateField> aggFields;
    for (size_t fi = 0; fi < innerAggregate.elements.size(); ++fi) {
      const auto& elem = innerAggregate.elements[fi];
      if (elem.operand.kind() != mir::MirOperandKind::Constant) { return zc::none; }
      auto carrier = integerCarrierFor(elem.operand.constantValue().type, semanticTypes);
      if (carrier == zc::none) { return zc::none; }
      const auto carrierValue = ZC_REQUIRE_NONNULL(carrier);
      auto operand = lirOperandFor(elem.operand, carrierValue);
      if (operand == zc::none) { return zc::none; }
      aggFields.add(AggregateField(zc::str("field", fi), carrierValue));
      info.concreteFieldCarriers.add(carrierValue);
      info.concreteFieldOperands.add(zc::mv(ZC_REQUIRE_NONNULL(operand)));
    }
    // Statement: StorageLive(existentialLocal).
    if (block.statements[stmtIdx + 2].kind() != mir::MirStatementKind::StorageLive ||
        block.statements[stmtIdx + 2].storageLocal() != existentialLocal.id) {
      return zc::none;
    }
    // Statement: Assign(existentialLocal = Erase(Move(concreteLocal), ...)).
    const auto& eraseAssign = block.statements[stmtIdx + 3].assignmentValue();
    if (block.statements[stmtIdx + 3].kind() != mir::MirStatementKind::Assign ||
        eraseAssign.destination.local() != existentialLocal.id ||
        eraseAssign.destination.projections().size() != 0 ||
        eraseAssign.value.kind() != mir::MirRvalueKind::Erase) {
      return zc::none;
    }
    const auto& erase = eraseAssign.value.eraseValue();
    if (erase.sourceType != concreteLocal.type || erase.targetType != existentialLocal.type ||
        erase.source.kind() != mir::MirOperandKind::Move ||
        erase.source.place().local() != concreteLocal.id ||
        erase.source.place().projections().size() != 0) {
      return zc::none;
    }
    erasedFields.add(zc::mv(info));
    localIdx += 2;
    stmtIdx += 4;
  }

  // Validate result local and outer aggregate.
  const auto& resultLocal = function.locals[localIdx];
  if (resultLocal.kind != mir::MirLocalKind::Temporary) { return zc::none; }
  if (block.statements[stmtIdx].kind() != mir::MirStatementKind::StorageLive ||
      block.statements[stmtIdx].storageLocal() != resultLocal.id) {
    return zc::none;
  }
  const auto& outerAssign = block.statements[stmtIdx + 1].assignmentValue();
  if (block.statements[stmtIdx + 1].kind() != mir::MirStatementKind::Assign ||
      outerAssign.destination.local() != resultLocal.id ||
      outerAssign.destination.projections().size() != 0 ||
      outerAssign.value.kind() != mir::MirRvalueKind::NominalAggregate) {
    return zc::none;
  }
  const auto& outerAggregate = outerAssign.value.nominalAggregateValue();
  if (outerAggregate.type != resultLocal.type) { return zc::none; }
  // Terminator: return the result local.
  const auto& returnValue = block.terminator.returnValue().value;
  if (block.terminator.kind() != mir::MirTerminatorKind::Return || returnValue == zc::none) {
    return zc::none;
  }
  ZC_IF_SOME(value, returnValue) {
    if (value.kind() == mir::MirOperandKind::Constant || value.place().local() != resultLocal.id ||
        value.place().projections().size() != 0) {
      return zc::none;
    }
  }

  // Build the existential carrier {dataPtr, vtablePtr}.
  const auto pointerCarrier = ValueType::pointer(0);
  zc::Vector<AggregateField> existentialFields;
  existentialFields.add(AggregateField(zc::str("data"), pointerCarrier));
  existentialFields.add(AggregateField(zc::str("vtable"), pointerCarrier));
  auto existentialCarrier = aggregateTypes.intern(zc::mv(existentialFields));
  if (existentialCarrier == zc::none) { return zc::none; }
  const auto existentialCarrierValue = ZC_REQUIRE_NONNULL(existentialCarrier);

  // Build the outer aggregate carrier: one field per outer element. Erased
  // fields use the existential carrier; non-erased fields use their integer
  // carrier.
  zc::Vector<AggregateField> outerFields;
  // Track which outer elements are erased and their erased-field index.
  zc::Vector<size_t> erasedElementIndices;
  for (size_t i = 0; i < outerAggregate.elements.size(); ++i) {
    const auto& elem = outerAggregate.elements[i];
    if (elem.operand.kind() == mir::MirOperandKind::Move) {
      // Erased element: find the matching erased field by local ordinal.
      bool found = false;
      for (size_t j = 0; j < erasedFields.size(); ++j) {
        if (elem.operand.place().local().ordinal() == 2 + 2 * j) {
          outerFields.add(AggregateField(zc::str("field", i), existentialCarrierValue));
          erasedElementIndices.add(j);
          found = true;
          break;
        }
      }
      if (!found) { return zc::none; }
    } else if (elem.operand.kind() == mir::MirOperandKind::Constant) {
      auto carrier = integerCarrierFor(elem.operand.constantValue().type, semanticTypes);
      if (carrier == zc::none) { return zc::none; }
      outerFields.add(AggregateField(zc::str("field", i), ZC_REQUIRE_NONNULL(carrier)));
      erasedElementIndices.add(SIZE_MAX);
    } else {
      return zc::none;
    }
  }
  auto outerCarrier = aggregateTypes.intern(zc::mv(outerFields));
  if (outerCarrier == zc::none) { return zc::none; }
  const auto outerCarrierValue = ZC_REQUIRE_NONNULL(outerCarrier);

  // LIR locals: ordinal 1 = result, then 4 per erased field.
  constexpr uint32_t resultOrdinal = 1;
  zc::Vector<Local> locals;
  locals.add(Local(resultOrdinal, outerCarrierValue));
  for (size_t i = 0; i < erasedFields.size(); ++i) {
    const uint32_t base = 2 + 4 * static_cast<uint32_t>(i);
    locals.add(Local(base, pointerCarrier));               // dataPtr
    locals.add(Local(base + 1, pointerCarrier));           // vtablePtr
    locals.add(Local(base + 2, existentialCarrierValue));  // existentialTmp
    locals.add(Local(base + 3, existentialCarrierValue));  // existential
  }

  // LIR statements: build fat pointers for each erased field, then insert
  // into the outer aggregate.
  zc::Vector<Statement> statements;
  for (size_t i = 0; i < erasedFields.size(); ++i) {
    const uint32_t base = 2 + 4 * static_cast<uint32_t>(i);
    const uint32_t dataPtrOrdinal = base;
    const uint32_t vtablePtrOrdinal = base + 1;
    const uint32_t existentialTmpOrdinal = base + 2;
    const uint32_t existentialOrdinal = base + 3;
    statements.add(
        Statement::globalAddr(dataPtrOrdinal, /*globalOrdinal=*/static_cast<uint32_t>(i + 1)));
    statements.add(
        Statement::vtableAddr(vtablePtrOrdinal, /*vtableOrdinal=*/static_cast<uint32_t>(i + 1)));
    statements.add(Statement::insertField(existentialTmpOrdinal, existentialOrdinal,
                                          /*fieldIndex=*/0, Operand::localUse(dataPtrOrdinal)));
    statements.add(Statement::insertField(existentialOrdinal, existentialTmpOrdinal,
                                          /*fieldIndex=*/1, Operand::localUse(vtablePtrOrdinal)));
  }
  // Insert each outer element into the result aggregate.
  for (size_t i = 0; i < outerAggregate.elements.size(); ++i) {
    const auto& elem = outerAggregate.elements[i];
    if (elem.operand.kind() == mir::MirOperandKind::Move) {
      const size_t erasedIdx = erasedElementIndices[i];
      const uint32_t existentialOrdinal = 2 + 4 * static_cast<uint32_t>(erasedIdx) + 3;
      statements.add(Statement::insertField(resultOrdinal, resultOrdinal, static_cast<uint32_t>(i),
                                            Operand::localUse(existentialOrdinal)));
    } else {
      auto carrier = integerCarrierFor(elem.operand.constantValue().type, semanticTypes);
      if (carrier == zc::none) { return zc::none; }
      auto operand = lirOperandFor(elem.operand, ZC_REQUIRE_NONNULL(carrier));
      if (operand == zc::none) { return zc::none; }
      statements.add(Statement::insertField(resultOrdinal, resultOrdinal, static_cast<uint32_t>(i),
                                            zc::mv(ZC_REQUIRE_NONNULL(operand))));
    }
  }

  auto entryId = LirBlockId::fromOrdinal(1);
  if (entryId == zc::none) { return zc::none; }
  zc::Vector<BasicBlock> blocks;
  blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(entryId), zc::mv(statements),
                        Terminator::returnLocal(resultOrdinal)));

  zc::Vector<Function> functions;
  zc::Vector<Local> noParameters;
  functions.add(Function(function.owner, zc::heapString("zom.dyn_field_aggregate_return"),
                         outerCarrierValue, zc::mv(noParameters), zc::mv(locals), zc::mv(blocks)));

  // Vtables and globals: one per erased field.
  zc::Vector<Vtable> vtables;
  zc::Vector<GlobalData> globals;
  for (size_t i = 0; i < erasedFields.size(); ++i) {
    auto& ef = erasedFields[i];
    zc::Vector<uint32_t> functionIndices;
    vtables.add(Vtable(/*ordinal=*/static_cast<uint32_t>(i + 1), identity::DefId{},
                       identity::ImplId{}, zc::mv(functionIndices)));
    // Build the concrete aggregate constant.
    zc::Vector<AggregateField> aggFields;
    for (size_t fi = 0; fi < ef.concreteFieldCarriers.size(); ++fi) {
      aggFields.add(AggregateField(zc::str("field", fi), ef.concreteFieldCarriers[fi]));
    }
    auto aggCarrier = aggregateTypes.intern(zc::mv(aggFields));
    if (aggCarrier == zc::none) { return zc::none; }
    auto aggConstant = AggregateConstant::from(aggregateTypes, ZC_REQUIRE_NONNULL(aggCarrier),
                                               zc::mv(ef.concreteFieldOperands));
    if (aggConstant == zc::none) { return zc::none; }
    globals.add(GlobalData(/*ordinal=*/static_cast<uint32_t>(i + 1),
                           zc::mv(ZC_REQUIRE_NONNULL(aggConstant))));
  }

  return Module(zc::mv(aggregateTypes), zc::mv(functions), zc::mv(vtables), zc::mv(globals));
}

zc::Maybe<Module> MirToLirLowering::lowerDynFieldAccessReturnModule(
    const mir::MirFunction& entry, const mir::MirFunction& leaf,
    const type::SemanticTypeStore& semanticTypes) {
  AggregateTypeTable aggregateTypes;
  // Leaf: a Method-sourced scalar constant-return function with one receiver
  // parameter local (the same shape lowerIndirectCallModuleWithLeaf admits).
  if (leaf.kind != mir::MirFunctionKind::Function ||
      leaf.sourceDefinitionKind != identity::DefinitionKind::Method || leaf.locals.size() != 1 ||
      leaf.blocks.size() != 1) {
    return zc::none;
  }
  const auto& leafReceiver = leaf.locals[0];
  if (leafReceiver.kind != mir::MirLocalKind::Parameter) { return zc::none; }
  auto leafCarrier = integerCarrierFor(leaf.resultType, semanticTypes);
  if (leafCarrier == zc::none) { return zc::none; }
  const auto leafCarrierValue = ZC_REQUIRE_NONNULL(leafCarrier);
  const auto& leafBlock = leaf.blocks[0];
  if (leafBlock.statements.size() != 0 ||
      leafBlock.terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& leafReturn = leafBlock.terminator.returnValue().value;
  if (leafReturn == zc::none) { return zc::none; }
  zc::Maybe<IntegerConstant> leafConstant;
  ZC_IF_SOME(value, leafReturn) {
    if (value.kind() != mir::MirOperandKind::Constant ||
        value.constantValue().type != leaf.resultType) {
      return zc::none;
    }
    const auto integer = value.constantValue().value.integerValue();
    if (integer == zc::none) { return zc::none; }
    auto bits = zeroExtendedBits(ZC_REQUIRE_NONNULL(integer), leafCarrierValue.integerWidth());
    if (bits == zc::none) { return zc::none; }
    leafConstant = IntegerConstant::from(leafCarrierValue, ZC_REQUIRE_NONNULL(bits));
  }
  if (leafConstant == zc::none) { return zc::none; }

  // Entry: a Function with 2*N+3 locals and 2 blocks. Block 1 has 4*N+5
  // statements followed by an IndirectCall terminator; block 2 is a Return.
  if (entry.kind != mir::MirFunctionKind::Function ||
      entry.sourceDefinitionKind != identity::DefinitionKind::Function ||
      entry.sourceScopes.size() != 1 || entry.blocks.size() != 2 ||
      entry.resultType != leaf.resultType) {
    return zc::none;
  }
  if (entry.locals.size() < 5 || (entry.locals.size() - 3) % 2 != 0) { return zc::none; }
  const size_t erasedCount = (entry.locals.size() - 3) / 2;
  const auto& entryBlock = entry.blocks[0];
  const auto* contBlock = mir::findCallContinuation(entry, entryBlock);
  if (contBlock == nullptr) { return zc::none; }
  if (entryBlock.statements.size() != 4 * erasedCount + 5 ||
      entryBlock.terminator.kind() != mir::MirTerminatorKind::IndirectCall ||
      contBlock->statements.size() != 0 ||
      contBlock->terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }

  // Validate and extract each erased field's concrete aggregate.
  struct ErasedFieldInfo {
    identity::SemanticTypeId concreteType;
    identity::SemanticTypeId existentialType;
    identity::DefId concreteDefinition;
    zc::Vector<ValueType> concreteFieldCarriers;
    zc::Vector<Operand> concreteFieldOperands;
  };
  zc::Vector<ErasedFieldInfo> erasedFields;

  size_t localIdx = 0;
  size_t stmtIdx = 0;
  for (size_t i = 0; i < erasedCount; ++i) {
    const auto& concreteLocal = entry.locals[localIdx];
    const auto& existentialLocal = entry.locals[localIdx + 1];
    if (concreteLocal.kind != mir::MirLocalKind::Temporary ||
        existentialLocal.kind != mir::MirLocalKind::Temporary) {
      return zc::none;
    }
    if (entryBlock.statements[stmtIdx].kind() != mir::MirStatementKind::StorageLive ||
        entryBlock.statements[stmtIdx].storageLocal() != concreteLocal.id) {
      return zc::none;
    }
    const auto& concreteAssign = entryBlock.statements[stmtIdx + 1].assignmentValue();
    if (entryBlock.statements[stmtIdx + 1].kind() != mir::MirStatementKind::Assign ||
        concreteAssign.destination.local() != concreteLocal.id ||
        concreteAssign.destination.projections().size() != 0 ||
        concreteAssign.value.kind() != mir::MirRvalueKind::NominalAggregate) {
      return zc::none;
    }
    const auto& innerAggregate = concreteAssign.value.nominalAggregateValue();
    if (innerAggregate.type != concreteLocal.type || innerAggregate.elements.size() == 0) {
      return zc::none;
    }
    ErasedFieldInfo info;
    info.concreteType = concreteLocal.type;
    info.existentialType = existentialLocal.type;
    info.concreteDefinition = innerAggregate.definition;
    for (size_t fi = 0; fi < innerAggregate.elements.size(); ++fi) {
      const auto& elem = innerAggregate.elements[fi];
      if (elem.operand.kind() != mir::MirOperandKind::Constant) { return zc::none; }
      auto carrier = integerCarrierFor(elem.operand.constantValue().type, semanticTypes);
      if (carrier == zc::none) { return zc::none; }
      const auto carrierValue = ZC_REQUIRE_NONNULL(carrier);
      auto operand = lirOperandFor(elem.operand, carrierValue);
      if (operand == zc::none) { return zc::none; }
      info.concreteFieldCarriers.add(carrierValue);
      info.concreteFieldOperands.add(zc::mv(ZC_REQUIRE_NONNULL(operand)));
    }
    if (entryBlock.statements[stmtIdx + 2].kind() != mir::MirStatementKind::StorageLive ||
        entryBlock.statements[stmtIdx + 2].storageLocal() != existentialLocal.id) {
      return zc::none;
    }
    const auto& eraseAssign = entryBlock.statements[stmtIdx + 3].assignmentValue();
    if (entryBlock.statements[stmtIdx + 3].kind() != mir::MirStatementKind::Assign ||
        eraseAssign.destination.local() != existentialLocal.id ||
        eraseAssign.destination.projections().size() != 0 ||
        eraseAssign.value.kind() != mir::MirRvalueKind::Erase) {
      return zc::none;
    }
    const auto& erase = eraseAssign.value.eraseValue();
    if (erase.sourceType != concreteLocal.type || erase.targetType != existentialLocal.type ||
        erase.source.kind() != mir::MirOperandKind::Move ||
        erase.source.place().local() != concreteLocal.id ||
        erase.source.place().projections().size() != 0) {
      return zc::none;
    }
    erasedFields.add(zc::mv(info));
    localIdx += 2;
    stmtIdx += 4;
  }

  // Zoo local (aggregate user local).
  const auto& zooLocal = entry.locals[localIdx];
  if (zooLocal.kind != mir::MirLocalKind::UserLocal) { return zc::none; }
  if (entryBlock.statements[stmtIdx].kind() != mir::MirStatementKind::StorageLive ||
      entryBlock.statements[stmtIdx].storageLocal() != zooLocal.id) {
    return zc::none;
  }
  const auto& outerAssign = entryBlock.statements[stmtIdx + 1].assignmentValue();
  if (entryBlock.statements[stmtIdx + 1].kind() != mir::MirStatementKind::Assign ||
      outerAssign.destination.local() != zooLocal.id ||
      outerAssign.destination.projections().size() != 0 ||
      outerAssign.value.kind() != mir::MirRvalueKind::NominalAggregate) {
    return zc::none;
  }
  const auto& outerAggregate = outerAssign.value.nominalAggregateValue();
  if (outerAggregate.type != zooLocal.type) { return zc::none; }
  stmtIdx += 2;
  ++localIdx;

  // Animal local (field-read user local).
  const auto& animalLocal = entry.locals[localIdx];
  if (animalLocal.kind != mir::MirLocalKind::UserLocal) { return zc::none; }
  if (entryBlock.statements[stmtIdx].kind() != mir::MirStatementKind::StorageLive ||
      entryBlock.statements[stmtIdx].storageLocal() != animalLocal.id) {
    return zc::none;
  }
  const auto& fieldAssign = entryBlock.statements[stmtIdx + 1].assignmentValue();
  if (entryBlock.statements[stmtIdx + 1].kind() != mir::MirStatementKind::Assign ||
      fieldAssign.destination.local() != animalLocal.id ||
      fieldAssign.destination.projections().size() != 0 ||
      fieldAssign.value.kind() != mir::MirRvalueKind::Use) {
    return zc::none;
  }
  const auto& fieldUse = fieldAssign.value.useValue().operand;
  if (fieldUse.kind() != mir::MirOperandKind::Move || fieldUse.place().local() != zooLocal.id ||
      fieldUse.place().projections().size() != 1) {
    return zc::none;
  }
  const auto& fieldProjection = fieldUse.place().projections()[0];
  if (fieldProjection.kind() != mir::MirProjectionKind::Field) { return zc::none; }
  // Find the field index in the outer aggregate that matches the projection.
  zc::Maybe<size_t> animalFieldIndex;
  for (size_t i = 0; i < outerAggregate.elements.size(); ++i) {
    if (outerAggregate.elements[i].field == fieldProjection.fieldValue().field) {
      animalFieldIndex = i;
      break;
    }
  }
  if (animalFieldIndex == zc::none) { return zc::none; }
  stmtIdx += 2;
  ++localIdx;

  // Result local.
  const auto& resultLocal = entry.locals[localIdx];
  if (resultLocal.kind != mir::MirLocalKind::Temporary || resultLocal.type != entry.resultType) {
    return zc::none;
  }
  if (entryBlock.statements[stmtIdx].kind() != mir::MirStatementKind::StorageLive ||
      entryBlock.statements[stmtIdx].storageLocal() != resultLocal.id) {
    return zc::none;
  }

  // IndirectCall terminator.
  const auto& indirectCall = entryBlock.terminator.indirectCallValue();
  if (indirectCall.arguments.size() != 0 ||
      indirectCall.effect.kind() != mir::MirCallEffectKind::NoActivation ||
      indirectCall.destination.local() != resultLocal.id ||
      indirectCall.destination.projections().size() != 0 ||
      indirectCall.normalTarget != contBlock->id || indirectCall.unwindTarget != zc::none) {
    return zc::none;
  }
  if (indirectCall.receiver.kind() == mir::MirOperandKind::Constant ||
      indirectCall.receiver.place().local() != animalLocal.id ||
      indirectCall.receiver.place().projections().size() != 0) {
    return zc::none;
  }
  // Continuation: return the result local.
  const auto& contReturn = contBlock->terminator.returnValue().value;
  if (contReturn == zc::none) { return zc::none; }
  ZC_IF_SOME(value, contReturn) {
    if (value.kind() == mir::MirOperandKind::Constant || value.place().local() != resultLocal.id ||
        value.place().projections().size() != 0) {
      return zc::none;
    }
  }

  // Build the existential carrier {dataPtr, vtablePtr}.
  const auto pointerCarrier = ValueType::pointer(0);
  zc::Vector<AggregateField> existentialFields;
  existentialFields.add(AggregateField(zc::str("data"), pointerCarrier));
  existentialFields.add(AggregateField(zc::str("vtable"), pointerCarrier));
  auto existentialCarrier = aggregateTypes.intern(zc::mv(existentialFields));
  if (existentialCarrier == zc::none) { return zc::none; }
  const auto existentialCarrierValue = ZC_REQUIRE_NONNULL(existentialCarrier);

  // Build the outer aggregate carrier: one field per outer element.
  zc::Vector<AggregateField> outerFields;
  zc::Vector<size_t> erasedElementIndices;
  for (size_t i = 0; i < outerAggregate.elements.size(); ++i) {
    const auto& elem = outerAggregate.elements[i];
    if (elem.operand.kind() == mir::MirOperandKind::Move) {
      bool found = false;
      for (size_t j = 0; j < erasedFields.size(); ++j) {
        if (elem.operand.place().local().ordinal() == 2 + 2 * j) {
          outerFields.add(AggregateField(zc::str("field", i), existentialCarrierValue));
          erasedElementIndices.add(j);
          found = true;
          break;
        }
      }
      if (!found) { return zc::none; }
    } else if (elem.operand.kind() == mir::MirOperandKind::Constant) {
      auto carrier = integerCarrierFor(elem.operand.constantValue().type, semanticTypes);
      if (carrier == zc::none) { return zc::none; }
      outerFields.add(AggregateField(zc::str("field", i), ZC_REQUIRE_NONNULL(carrier)));
      erasedElementIndices.add(SIZE_MAX);
    } else {
      return zc::none;
    }
  }
  auto outerCarrier = aggregateTypes.intern(zc::mv(outerFields));
  if (outerCarrier == zc::none) { return zc::none; }
  const auto outerCarrierValue = ZC_REQUIRE_NONNULL(outerCarrier);

  auto resultCarrier = integerCarrierFor(entry.resultType, semanticTypes);
  if (resultCarrier == zc::none) { return zc::none; }
  const auto resultCarrierValue = ZC_REQUIRE_NONNULL(resultCarrier);

  // LIR local layout:
  //   Ordinal 1: zooLocal (aggregate carrier)
  //   Per erased field i: dataPtr (2+4i), vtablePtr (3+4i), existentialTmp
  //   (4+4i), existential (5+4i)
  //   After erased fields: animalLocal (2+4N), animalDataPtr (3+4N),
  //   animalVtablePtr (4+4N), fnPtr (5+4N), resultLocal (6+4N)
  constexpr uint32_t zooOrdinal = 1;
  const uint32_t animalOrdinal = 2 + 4 * static_cast<uint32_t>(erasedCount);
  const uint32_t animalDataPtrOrdinal = animalOrdinal + 1;
  const uint32_t animalVtablePtrOrdinal = animalOrdinal + 2;
  const uint32_t fnPtrOrdinal = animalOrdinal + 3;
  const uint32_t resultOrdinal = animalOrdinal + 4;

  zc::Vector<Local> entryLocals;
  entryLocals.add(Local(zooOrdinal, outerCarrierValue));
  for (size_t i = 0; i < erasedFields.size(); ++i) {
    const uint32_t base = 2 + 4 * static_cast<uint32_t>(i);
    entryLocals.add(Local(base, pointerCarrier));
    entryLocals.add(Local(base + 1, pointerCarrier));
    entryLocals.add(Local(base + 2, existentialCarrierValue));
    entryLocals.add(Local(base + 3, existentialCarrierValue));
  }
  entryLocals.add(Local(animalOrdinal, existentialCarrierValue));
  entryLocals.add(Local(animalDataPtrOrdinal, pointerCarrier));
  entryLocals.add(Local(animalVtablePtrOrdinal, pointerCarrier));
  entryLocals.add(Local(fnPtrOrdinal, pointerCarrier));
  entryLocals.add(Local(resultOrdinal, resultCarrierValue));

  // LIR statements.
  zc::Vector<Statement> entryStatements;
  for (size_t i = 0; i < erasedFields.size(); ++i) {
    const uint32_t base = 2 + 4 * static_cast<uint32_t>(i);
    const uint32_t dataPtrOrdinal = base;
    const uint32_t vtablePtrOrdinal = base + 1;
    const uint32_t existentialTmpOrdinal = base + 2;
    const uint32_t existentialOrdinal = base + 3;
    entryStatements.add(
        Statement::globalAddr(dataPtrOrdinal, /*globalOrdinal=*/static_cast<uint32_t>(i + 1)));
    entryStatements.add(
        Statement::vtableAddr(vtablePtrOrdinal, /*vtableOrdinal=*/static_cast<uint32_t>(i + 1)));
    entryStatements.add(Statement::insertField(existentialTmpOrdinal, existentialOrdinal,
                                               /*fieldIndex=*/0,
                                               Operand::localUse(dataPtrOrdinal)));
    entryStatements.add(Statement::insertField(existentialOrdinal, existentialTmpOrdinal,
                                               /*fieldIndex=*/1,
                                               Operand::localUse(vtablePtrOrdinal)));
  }
  // Insert each outer element into the zoo aggregate.
  for (size_t i = 0; i < outerAggregate.elements.size(); ++i) {
    const auto& elem = outerAggregate.elements[i];
    if (elem.operand.kind() == mir::MirOperandKind::Move) {
      const size_t erasedIdx = erasedElementIndices[i];
      const uint32_t existentialOrdinal = 2 + 4 * static_cast<uint32_t>(erasedIdx) + 3;
      entryStatements.add(Statement::insertField(zooOrdinal, zooOrdinal, static_cast<uint32_t>(i),
                                                 Operand::localUse(existentialOrdinal)));
    } else {
      auto carrier = integerCarrierFor(elem.operand.constantValue().type, semanticTypes);
      if (carrier == zc::none) { return zc::none; }
      auto operand = lirOperandFor(elem.operand, ZC_REQUIRE_NONNULL(carrier));
      if (operand == zc::none) { return zc::none; }
      entryStatements.add(Statement::insertField(zooOrdinal, zooOrdinal, static_cast<uint32_t>(i),
                                                 zc::mv(ZC_REQUIRE_NONNULL(operand))));
    }
  }
  // Extract the animal field from the zoo aggregate.
  const uint32_t animalFieldIdx = static_cast<uint32_t>(ZC_ASSERT_NONNULL(animalFieldIndex));
  entryStatements.add(Statement::extractField(animalOrdinal, zooOrdinal, animalFieldIdx));
  // Extract the data and vtable pointers from the existential carrier.
  entryStatements.add(
      Statement::extractField(animalDataPtrOrdinal, animalOrdinal, /*fieldIndex=*/0));
  entryStatements.add(
      Statement::extractField(animalVtablePtrOrdinal, animalOrdinal, /*fieldIndex=*/1));
  // Load the method function pointer from the vtable slot.
  entryStatements.add(
      Statement::vtableSlotLoad(fnPtrOrdinal, animalVtablePtrOrdinal, /*slotIndex=*/0));

  // Indirect call through the function pointer, passing the data pointer as
  // the receiver argument.
  zc::Vector<Operand> arguments;
  arguments.add(Operand::localUse(animalDataPtrOrdinal));
  zc::Vector<ValueType> parameterCarriers;
  parameterCarriers.add(pointerCarrier);
  auto entryId = LirBlockId::fromOrdinal(1);
  auto contId = LirBlockId::fromOrdinal(2);
  if (entryId == zc::none || contId == zc::none) { return zc::none; }
  auto indirectTerminator =
      Terminator::indirectCall(fnPtrOrdinal, resultOrdinal, zc::mv(arguments), resultCarrierValue,
                               zc::mv(parameterCarriers), ZC_REQUIRE_NONNULL(contId));
  if (indirectTerminator == zc::none) { return zc::none; }

  zc::Vector<BasicBlock> entryBlocks;
  entryBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(entryId), zc::mv(entryStatements),
                             ZC_REQUIRE_NONNULL(zc::mv(indirectTerminator))));
  entryBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(contId), Terminator::returnLocal(resultOrdinal)));

  zc::Vector<Function> functions;
  zc::Vector<Local> noParameters;
  functions.add(Function(entry.owner, zc::heapString("zom.module_init"), resultCarrierValue,
                         zc::mv(noParameters), zc::mv(entryLocals), zc::mv(entryBlocks)));

  // Leaf function: one-block constant return with a receiver pointer parameter.
  {
    auto leafEntryId = LirBlockId::fromOrdinal(1);
    if (leafEntryId == zc::none) { return zc::none; }
    zc::Vector<BasicBlock> leafBlocks;
    leafBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(leafEntryId),
                              Terminator::returnInteger(ZC_REQUIRE_NONNULL(leafConstant))));
    zc::Vector<Local> leafParameters;
    leafParameters.add(Local(leafReceiver.id.ordinal(), pointerCarrier));
    zc::Vector<Local> noLocals;
    functions.add(Function(leaf.owner, zc::heapString("zom.leaf"), leafCarrierValue,
                           zc::mv(leafParameters), zc::mv(noLocals), zc::mv(leafBlocks)));
  }

  // Vtable: the interface from the IndirectCall terminator, with the leaf
  // function index (1) as the sole method implementation.
  zc::Vector<Vtable> vtables;
  zc::Vector<uint32_t> functionIndices;
  functionIndices.add(/*leafFunctionIndex=*/1);
  vtables.add(
      Vtable(/*ordinal=*/1, indirectCall.interface, identity::ImplId{}, zc::mv(functionIndices)));

  // Globals: one per erased field, holding the concrete aggregate constant.
  zc::Vector<GlobalData> globals;
  for (size_t i = 0; i < erasedFields.size(); ++i) {
    auto& ef = erasedFields[i];
    zc::Vector<AggregateField> aggFields;
    for (size_t fi = 0; fi < ef.concreteFieldCarriers.size(); ++fi) {
      aggFields.add(AggregateField(zc::str("field", fi), ef.concreteFieldCarriers[fi]));
    }
    auto aggCarrier = aggregateTypes.intern(zc::mv(aggFields));
    if (aggCarrier == zc::none) { return zc::none; }
    auto aggConstant = AggregateConstant::from(aggregateTypes, ZC_REQUIRE_NONNULL(aggCarrier),
                                               zc::mv(ef.concreteFieldOperands));
    if (aggConstant == zc::none) { return zc::none; }
    globals.add(GlobalData(/*ordinal=*/static_cast<uint32_t>(i + 1),
                           zc::mv(ZC_REQUIRE_NONNULL(aggConstant))));
  }

  return Module(zc::mv(aggregateTypes), zc::mv(functions), zc::mv(vtables), zc::mv(globals));
}

zc::Maybe<Module> MirToLirLowering::lowerCallInConditionModule(
    const mir::MirFunction& caller, const mir::MirFunction& callee,
    const type::SemanticTypeStore& semanticTypes) {
  // Callee: two bool parameters and one bool result, one block that
  // StorageLives the result, Assigns BitAnd(param0, param1) into it, and
  // Returns it.
  if (callee.kind != mir::MirFunctionKind::Function || callee.locals.size() != 3 ||
      callee.blocks.size() != 1) {
    return zc::none;
  }
  const auto& calleeParam0 = callee.locals[0];
  const auto& calleeParam1 = callee.locals[1];
  const auto& calleeResult = callee.locals[2];
  if (calleeParam0.kind != mir::MirLocalKind::Parameter ||
      calleeParam1.kind != mir::MirLocalKind::Parameter ||
      calleeResult.kind != mir::MirLocalKind::FunctionResult) {
    return zc::none;
  }
  auto calleeBoolCarrier = boolCarrierFor(calleeResult.type, semanticTypes);
  if (calleeBoolCarrier == zc::none) { return zc::none; }
  const auto calleeBoolCarrierValue = ZC_REQUIRE_NONNULL(calleeBoolCarrier);
  if (boolCarrierFor(calleeParam0.type, semanticTypes) == zc::none ||
      boolCarrierFor(calleeParam1.type, semanticTypes) == zc::none) {
    return zc::none;
  }
  const auto& calleeBlock = callee.blocks[0];
  if (calleeBlock.statements.size() != 2 ||
      calleeBlock.statements[0].kind() != mir::MirStatementKind::StorageLive ||
      calleeBlock.statements[0].storageLocal() != calleeResult.id ||
      calleeBlock.statements[1].kind() != mir::MirStatementKind::Assign) {
    return zc::none;
  }
  const auto& calleeAssign = calleeBlock.statements[1].assignmentValue();
  if (calleeAssign.destination.local() != calleeResult.id ||
      calleeAssign.destination.projections().size() != 0 ||
      calleeAssign.initialization != mir::MirInitializationKind::Initialize ||
      calleeAssign.value.kind() != mir::MirRvalueKind::Arithmetic) {
    return zc::none;
  }
  const auto& calleeArith = calleeAssign.value.arithmeticValue();
  if (calleeArith.op != mir::MirArithmeticOperator::BitAnd ||
      calleeArith.resultType != calleeResult.type) {
    return zc::none;
  }
  auto calleeBitAndOp = lirArithmeticOpFor(calleeArith, semanticTypes);
  if (calleeBitAndOp == zc::none) { return zc::none; }
  if (calleeArith.left.kind() == mir::MirOperandKind::Constant ||
      calleeArith.left.place().local() != calleeParam0.id ||
      calleeArith.left.place().projections().size() != 0 ||
      calleeArith.right.kind() == mir::MirOperandKind::Constant ||
      calleeArith.right.place().local() != calleeParam1.id ||
      calleeArith.right.place().projections().size() != 0) {
    return zc::none;
  }
  if (calleeBlock.terminator.kind() != mir::MirTerminatorKind::Return) { return zc::none; }
  const auto& calleeReturn = calleeBlock.terminator.returnValue().value;
  if (calleeReturn == zc::none) { return zc::none; }
  bool calleeReturnsResult = false;
  ZC_IF_SOME(value, calleeReturn) {
    calleeReturnsResult = value.kind() != mir::MirOperandKind::Constant &&
                          value.place().local() == calleeResult.id &&
                          value.place().projections().size() == 0;
  }
  if (!calleeReturnsResult) { return zc::none; }

  // Caller: two locals (i32 function result at ordinal 1, bool call-result
  // temporary at ordinal 2), five blocks: entry (StorageLive x2 + Call), switch
  // (SwitchInt), then (Assign + Goto), else (Assign + Goto), join (Return).
  if (caller.kind != mir::MirFunctionKind::Function || caller.locals.size() != 2 ||
      caller.blocks.size() != 5) {
    return zc::none;
  }
  const auto& callerResult = caller.locals[0];
  const auto& callerCallResult = caller.locals[1];
  if (callerResult.kind != mir::MirLocalKind::FunctionResult ||
      callerCallResult.kind != mir::MirLocalKind::Temporary) {
    return zc::none;
  }
  if (boolCarrierFor(callerCallResult.type, semanticTypes) == zc::none) { return zc::none; }
  auto callerResultCarrier = integerCarrierFor(callerResult.type, semanticTypes);
  if (callerResultCarrier == zc::none) { return zc::none; }
  const auto callerResultCarrierValue = ZC_REQUIRE_NONNULL(callerResultCarrier);
  if (callerResult.type != caller.resultType) { return zc::none; }

  const auto& entry = caller.blocks[0];
  const auto* switchBlock = mir::findCallContinuation(caller, entry);
  if (switchBlock == nullptr) { return zc::none; }

  // Entry: StorageLive(result); StorageLive(callResult); Call(callee, args
  // -> callResult, normalTarget=switchBlock).
  if (entry.statements.size() != 2 ||
      entry.statements[0].kind() != mir::MirStatementKind::StorageLive ||
      entry.statements[0].storageLocal() != callerResult.id ||
      entry.statements[1].kind() != mir::MirStatementKind::StorageLive ||
      entry.statements[1].storageLocal() != callerCallResult.id ||
      entry.terminator.kind() != mir::MirTerminatorKind::Call) {
    return zc::none;
  }
  const auto& call = entry.terminator.callValue();
  if (!call.callee.isSourceFor(callee.owner) || call.destination.local() != callerCallResult.id ||
      call.destination.projections().size() != 0 || call.unwindTarget != zc::none) {
    return zc::none;
  }

  // Switch: SwitchInt(callResult) { true -> then, false -> else }, default else.
  if (switchBlock->statements.size() != 0 ||
      switchBlock->terminator.kind() != mir::MirTerminatorKind::SwitchInt) {
    return zc::none;
  }
  const auto& switchInt = switchBlock->terminator.switchIntValue();
  if (switchInt.discriminant.kind() == mir::MirOperandKind::Constant ||
      switchInt.discriminant.place().local() != callerCallResult.id ||
      switchInt.discriminant.place().projections().size() != 0 || switchInt.arms.size() != 2) {
    return zc::none;
  }
  const auto* thenBlock = mir::findBlockById(caller, switchInt.arms[0].target);
  const auto* elseBlock = mir::findBlockById(caller, switchInt.arms[1].target);
  if (thenBlock == nullptr || elseBlock == nullptr || switchInt.defaultTarget != elseBlock->id) {
    return zc::none;
  }
  // Both arms Goto the same join block.
  if (thenBlock->terminator.kind() != mir::MirTerminatorKind::Goto) { return zc::none; }
  const auto* joinBlock = mir::findBlockById(caller, thenBlock->terminator.gotoValue().target);
  if (joinBlock == nullptr || elseBlock->terminator.kind() != mir::MirTerminatorKind::Goto ||
      elseBlock->terminator.gotoValue().target != joinBlock->id) {
    return zc::none;
  }

  // Each arm: one Initialize Assign of an i32 constant into the result local,
  // then Goto join.
  auto lowerArm = [&](const mir::MirBasicBlock& branch) -> zc::Maybe<zc::Vector<Statement>> {
    if (branch.statements.size() != 1 ||
        branch.statements[0].kind() != mir::MirStatementKind::Assign ||
        branch.terminator.kind() != mir::MirTerminatorKind::Goto ||
        branch.terminator.gotoValue().target != joinBlock->id) {
      return zc::none;
    }
    const auto& assignment = branch.statements[0].assignmentValue();
    if (assignment.destination.local() != callerResult.id ||
        assignment.destination.projections().size() != 0 ||
        assignment.initialization != mir::MirInitializationKind::Initialize ||
        assignment.value.kind() != mir::MirRvalueKind::Use) {
      return zc::none;
    }
    const auto& operand = assignment.value.useValue().operand;
    if (operand.kind() != mir::MirOperandKind::Constant ||
        operand.constantValue().type != caller.resultType) {
      return zc::none;
    }
    auto lowered = lirOperandFor(operand, callerResultCarrierValue);
    if (lowered == zc::none) { return zc::none; }
    zc::Vector<Statement> statements;
    statements.add(
        Statement::assign(callerResult.id.ordinal(), zc::mv(ZC_REQUIRE_NONNULL(lowered))));
    return zc::mv(statements);
  };
  auto thenStatements = lowerArm(*thenBlock);
  auto elseStatements = lowerArm(*elseBlock);
  if (thenStatements == zc::none || elseStatements == zc::none) { return zc::none; }

  // Join: no statements; Return(result).
  if (joinBlock->statements.size() != 0 ||
      joinBlock->terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& joinReturn = joinBlock->terminator.returnValue().value;
  if (joinReturn == zc::none) { return zc::none; }
  bool joinReturnsResult = false;
  ZC_IF_SOME(value, joinReturn) {
    joinReturnsResult = value.kind() != mir::MirOperandKind::Constant &&
                        value.place().local() == callerResult.id &&
                        value.place().projections().size() == 0;
  }
  if (!joinReturnsResult) { return zc::none; }

  // Lower the call arguments: each is a bool constant (the admitted shape
  // passes literal arguments).
  zc::Vector<Operand> argumentOperands;
  for (const auto& argument : call.arguments) {
    if (argument.kind() != mir::MirOperandKind::Constant) { return zc::none; }
    auto lowered = lirOperandFor(argument, calleeBoolCarrierValue);
    if (lowered == zc::none) { return zc::none; }
    argumentOperands.add(zc::mv(ZC_REQUIRE_NONNULL(lowered)));
  }

  // Build the LIR module.
  auto callerEntryId = LirBlockId::fromOrdinal(1);
  auto callerSwitchId = LirBlockId::fromOrdinal(2);
  auto callerThenId = LirBlockId::fromOrdinal(3);
  auto callerElseId = LirBlockId::fromOrdinal(4);
  auto callerJoinId = LirBlockId::fromOrdinal(5);
  auto calleeEntryId = LirBlockId::fromOrdinal(1);
  if (callerEntryId == zc::none || callerSwitchId == zc::none || callerThenId == zc::none ||
      callerElseId == zc::none || callerJoinId == zc::none || calleeEntryId == zc::none) {
    return zc::none;
  }

  zc::Vector<Function> functions;

  // Function 0: the caller. Entry calls the callee (function index 1) into the
  // bool call-result slot, then the switch block CondBranches on it. The arms
  // assign i32 constants and join at the Return.
  {
    zc::Vector<BasicBlock> callerBlocks;
    {
      zc::Vector<Statement> none;
      auto callTerminator = Terminator::callFunction(
          /*calleeIndex=*/1, callerCallResult.id.ordinal(), zc::mv(argumentOperands),
          ZC_REQUIRE_NONNULL(callerSwitchId));
      if (callTerminator == zc::none) { return zc::none; }
      callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerEntryId), zc::mv(none),
                                  ZC_REQUIRE_NONNULL(zc::mv(callTerminator))));
    }
    {
      zc::Vector<Statement> none;
      callerBlocks.add(BasicBlock(
          ZC_REQUIRE_NONNULL(callerSwitchId), zc::mv(none),
          Terminator::condBranch(callerCallResult.id.ordinal(), ZC_REQUIRE_NONNULL(callerThenId),
                                 ZC_REQUIRE_NONNULL(callerElseId))));
    }
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerThenId),
                                zc::mv(ZC_REQUIRE_NONNULL(thenStatements)),
                                Terminator::gotoBlock(ZC_REQUIRE_NONNULL(callerJoinId))));
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerElseId),
                                zc::mv(ZC_REQUIRE_NONNULL(elseStatements)),
                                Terminator::gotoBlock(ZC_REQUIRE_NONNULL(callerJoinId))));
    {
      zc::Vector<Statement> none;
      callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerJoinId), zc::mv(none),
                                  Terminator::returnLocal(callerResult.id.ordinal())));
    }
    zc::Vector<Local> parameters;
    zc::Vector<Local> locals;
    locals.add(Local(callerResult.id.ordinal(), callerResultCarrierValue));
    locals.add(Local(callerCallResult.id.ordinal(), calleeBoolCarrierValue));
    functions.add(Function(caller.owner, moduleEntrySymbol(0), callerResultCarrierValue,
                           zc::mv(parameters), zc::mv(locals), zc::mv(callerBlocks)));
  }

  // Function 1: the callee. One block: Arithmetic(BitAnd, result, param0,
  // param1) then ReturnLocal(result).
  {
    zc::Vector<BasicBlock> calleeBlocks;
    zc::Vector<Statement> statements;
    statements.add(Statement::arithmetic(calleeResult.id.ordinal(),
                                         ZC_REQUIRE_NONNULL(calleeBitAndOp),
                                         Operand::localUse(calleeParam0.id.ordinal()),
                                         Operand::localUse(calleeParam1.id.ordinal())));
    calleeBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(calleeEntryId), zc::mv(statements),
                                Terminator::returnLocal(calleeResult.id.ordinal())));
    zc::Vector<Local> parameters;
    parameters.add(Local(calleeParam0.id.ordinal(), calleeBoolCarrierValue));
    parameters.add(Local(calleeParam1.id.ordinal(), calleeBoolCarrierValue));
    zc::Vector<Local> locals;
    locals.add(Local(calleeResult.id.ordinal(), calleeBoolCarrierValue));
    functions.add(Function(callee.owner, zc::heapString("zom.callee"), calleeBoolCarrierValue,
                           zc::mv(parameters), zc::mv(locals), zc::mv(calleeBlocks)));
  }

  return Module(zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerGeneralScalarFunction(
    const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes) {
  // Construct-level translation instead of a shape template. Every shape
  // template above re-derives one whole-function syntax pattern; this pass maps
  // each supported MIR construct directly to an LIR operation and preserves
  // dense block and slot ordinals.
  //
  // Admission is decided from the MIR alone: one source scope, dense one-based
  // block and local ordinals (the bijection is ordinal-based), a scalar
  // integer-or-bool carrier for the result and every local, and only constructs
  // with a LIR counterpart below. Everything else declines so the caller keeps
  // trying its remaining templates and ultimately fails closed.
  if (function.kind != mir::MirFunctionKind::Function || function.sourceScopes.size() != 1 ||
      function.blocks.size() == 0 || function.locals.size() == 0) {
    return zc::none;
  }
  for (uint32_t i = 0; i < function.blocks.size(); ++i) {
    if (function.blocks[i].id.ordinal() != i + 1) { return zc::none; }
  }
  size_t parameterCount = 0;
  while (parameterCount < function.locals.size() &&
         function.locals[parameterCount].kind == mir::MirLocalKind::Parameter) {
    ++parameterCount;
  }
  for (size_t i = 0; i < function.locals.size(); ++i) {
    if (function.locals[i].id.ordinal() != i + 1) { return zc::none; }
    if (i >= parameterCount && function.locals[i].kind == mir::MirLocalKind::Parameter) {
      return zc::none;
    }
  }

  // Resolve each scalar slot through the semantic type store,
  // so a one-bit comparison temporary sits beside an integer result slot. Any
  // width that resolves to neither declines.
  auto carrierOf = [&](identity::SemanticTypeId type) -> zc::Maybe<ValueType> {
    auto integer = integerCarrierFor(type, semanticTypes);
    if (integer != zc::none) { return integer; }
    return boolCarrierFor(type, semanticTypes);
  };
  auto resultCarrier = carrierOf(function.resultType);
  if (resultCarrier == zc::none) { return zc::none; }
  zc::Vector<ValueType> slotCarriers;
  for (const auto& local : function.locals) {
    auto slotCarrier = carrierOf(local.type);
    if (slotCarrier == zc::none) { return zc::none; }
    slotCarriers.add(ZC_REQUIRE_NONNULL(slotCarrier));
  }

  // A place operand must be an unprojected local slot this function declares.
  auto slotCarrierFor = [&](uint32_t ordinal) -> zc::Maybe<ValueType> {
    if (ordinal == 0 || ordinal > slotCarriers.size()) { return zc::none; }
    return slotCarriers[ordinal - 1];
  };
  // Lowers one operand at the carrier its own type resolves to. Comparison
  // operands do not share the one-bit result slot, so the carrier comes from
  // the operand, never from the destination.
  auto operandFor = [&](const mir::MirOperand& operand) -> zc::Maybe<Operand> {
    if (operand.kind() == mir::MirOperandKind::Constant) {
      auto carrier = carrierOf(operand.constantValue().type);
      if (carrier == zc::none) { return zc::none; }
      return lirOperandFor(operand, ZC_REQUIRE_NONNULL(carrier));
    }
    if (operand.place().projections().size() != 0) { return zc::none; }
    auto carrier = slotCarrierFor(operand.place().local().ordinal());
    if (carrier == zc::none) { return zc::none; }
    return lirOperandFor(operand, ZC_REQUIRE_NONNULL(carrier));
  };

  zc::Vector<BasicBlock> blocks;
  for (uint32_t b = 0; b < function.blocks.size(); ++b) {
    const auto& source = function.blocks[b];
    zc::Vector<Statement> statements;
    for (const auto& statement : source.statements) {
      switch (statement.kind()) {
        case mir::MirStatementKind::StorageLive:
        case mir::MirStatementKind::StorageDead:
        case mir::MirStatementKind::UnsafeScopeBoundary:
          // LIR slots are always-live stack slots and the unsafe boundary is a
          // frontend marker, so neither carries a LIR effect in this slice.
          break;
        case mir::MirStatementKind::Assign: {
          const auto& assignment = statement.assignmentValue();
          if (assignment.destination.projections().size() != 0) { return zc::none; }
          const uint32_t destination = assignment.destination.local().ordinal();
          if (destination == 0 || destination > function.locals.size()) { return zc::none; }
          switch (assignment.value.kind()) {
            case mir::MirRvalueKind::Use: {
              auto lowered = operandFor(assignment.value.useValue().operand);
              if (lowered == zc::none) { return zc::none; }
              statements.add(Statement::assign(destination, zc::mv(ZC_REQUIRE_NONNULL(lowered))));
              break;
            }
            case mir::MirRvalueKind::Arithmetic: {
              const auto& arithmetic = assignment.value.arithmeticValue();
              auto op = lirArithmeticOpFor(arithmetic, semanticTypes);
              if (op == zc::none) { return zc::none; }
              auto left = operandFor(arithmetic.left);
              auto right = operandFor(arithmetic.right);
              if (left == zc::none || right == zc::none) { return zc::none; }
              statements.add(Statement::arithmetic(destination, ZC_REQUIRE_NONNULL(op),
                                                   zc::mv(ZC_REQUIRE_NONNULL(left)),
                                                   zc::mv(ZC_REQUIRE_NONNULL(right))));
              break;
            }
            case mir::MirRvalueKind::Comparison: {
              const auto& comparison = assignment.value.comparisonValue();
              auto left = operandFor(comparison.left);
              auto right = operandFor(comparison.right);
              if (left == zc::none || right == zc::none) { return zc::none; }
              statements.add(Statement::compare(
                  destination, lirComparisonOpFor(comparison, semanticTypes),
                  zc::mv(ZC_REQUIRE_NONNULL(left)), zc::mv(ZC_REQUIRE_NONNULL(right))));
              break;
            }
            default:
              // Nominal aggregates, erasure, error unions, field extraction, and
              // deinitialization each need their own carrier model.
              return zc::none;
          }
          break;
        }
        default:
          return zc::none;
      }
    }

    // Terminators map one-to-one; the block ordinal itself is the bijection.
    zc::Maybe<Terminator> terminator;
    const auto blockId = LirBlockId::fromOrdinal(b + 1);
    if (blockId == zc::none) { return zc::none; }
    switch (source.terminator.kind()) {
      case mir::MirTerminatorKind::Return: {
        const auto& returned = source.terminator.returnValue().value;
        if (returned == zc::none) { return zc::none; }
        const auto& operand = ZC_ASSERT_NONNULL(returned);
        if (operand.kind() == mir::MirOperandKind::Constant) {
          // A constant return carries its bits in the terminator rather than a
          // slot, which is the folded mode the validator admits.
          const auto integer = operand.constantValue().value.integerValue();
          const auto boolean = operand.constantValue().value.booleanValue();
          const ValueType& constantCarrier = ZC_REQUIRE_NONNULL(resultCarrier);
          zc::Maybe<IntegerConstant> constant;
          if (boolean != zc::none) {
            if (constantCarrier.kind() != ValueTypeKind::Integer ||
                constantCarrier.integerWidth() != IntegerBitWidth::Bit1) {
              return zc::none;
            }
            constant = IntegerConstant::from(constantCarrier, ZC_ASSERT_NONNULL(boolean) ? 1 : 0);
          } else if (integer != zc::none) {
            auto bits =
                zeroExtendedBits(ZC_REQUIRE_NONNULL(integer), constantCarrier.integerWidth());
            if (bits == zc::none) {
              bits = signExtendedBits(ZC_REQUIRE_NONNULL(integer), constantCarrier.integerWidth());
            }
            if (bits == zc::none) { return zc::none; }
            constant = IntegerConstant::from(constantCarrier, ZC_REQUIRE_NONNULL(bits));
          } else {
            return zc::none;
          }
          if (constant == zc::none) { return zc::none; }
          terminator = Terminator::returnInteger(ZC_REQUIRE_NONNULL(constant));
          break;
        }
        if (operand.place().projections().size() != 0) { return zc::none; }
        const uint32_t ordinal = operand.place().local().ordinal();
        if (ordinal == 0 || ordinal > function.locals.size()) { return zc::none; }
        terminator = Terminator::returnLocal(ordinal);
        break;
      }
      case mir::MirTerminatorKind::Goto: {
        auto target = LirBlockId::fromOrdinal(source.terminator.gotoValue().target.ordinal());
        if (target == zc::none) { return zc::none; }
        terminator = Terminator::gotoBlock(ZC_REQUIRE_NONNULL(target));
        break;
      }
      case mir::MirTerminatorKind::SwitchInt: {
        // The two-way boolean diamond: a true arm plus a false default. LIR
        // models exactly that shape, and the validator reads the arm value to
        // prove polarity, so anything else stays outside the slice.
        const auto& switchInt = source.terminator.switchIntValue();
        if (switchInt.arms.size() != 2) { return zc::none; }
        if (switchInt.discriminant.kind() == mir::MirOperandKind::Constant ||
            switchInt.discriminant.place().projections().size() != 0) {
          return zc::none;
        }
        const auto trueValue = switchInt.arms[0].value.booleanValue();
        if (trueValue == zc::none || !ZC_ASSERT_NONNULL(trueValue)) { return zc::none; }
        auto trueTarget = LirBlockId::fromOrdinal(switchInt.arms[0].target.ordinal());
        auto falseTarget = LirBlockId::fromOrdinal(switchInt.defaultTarget.ordinal());
        if (trueTarget == zc::none || falseTarget == zc::none) { return zc::none; }
        const uint32_t condition = switchInt.discriminant.place().local().ordinal();
        if (condition == 0 || condition > function.locals.size()) { return zc::none; }
        terminator = Terminator::condBranch(condition, ZC_REQUIRE_NONNULL(trueTarget),
                                            ZC_REQUIRE_NONNULL(falseTarget));
        break;
      }
      case mir::MirTerminatorKind::TaskJoin: {
        // RFC 0066 G4-3: the join moves the i64 handle parameter into the
        // runtime join entry, which returns the i64 answer into the
        // destination slot, then continues to the normal block. Both slots are
        // declared MIR locals, so the dense one-to-one slot correspondence is
        // preserved and no slot is synthesized. The fixed runtime symbol is
        // terminator-local, not a module function reference.
        const auto& join = source.terminator.taskJoinValue();
        if (join.handle.kind() != mir::MirOperandKind::Move ||
            join.handle.place().projections().size() != 0 ||
            join.destination.projections().size() != 0) {
          return zc::none;
        }
        const uint32_t handleOrdinal = join.handle.place().local().ordinal();
        const uint32_t destinationOrdinal = join.destination.local().ordinal();
        auto handleCarrier = slotCarrierFor(handleOrdinal);
        auto destinationCarrier = slotCarrierFor(destinationOrdinal);
        if (handleCarrier == zc::none || destinationCarrier == zc::none) { return zc::none; }
        auto normalTarget = LirBlockId::fromOrdinal(join.normalTarget.ordinal());
        if (normalTarget == zc::none) { return zc::none; }
        zc::Vector<Operand> arguments;
        arguments.add(Operand::localUse(handleOrdinal));
        zc::Vector<ValueType> parameterCarriers;
        parameterCarriers.add(ZC_REQUIRE_NONNULL(handleCarrier));
        auto lowered =
            Terminator::externCall(zc::heapString("__zom_task_join"), destinationOrdinal,
                                   zc::mv(arguments), ZC_REQUIRE_NONNULL(destinationCarrier),
                                   zc::mv(parameterCarriers), ZC_REQUIRE_NONNULL(normalTarget));
        if (lowered == zc::none) { return zc::none; }
        terminator = zc::mv(ZC_REQUIRE_NONNULL(lowered));
        break;
      }
      default:
        // Calls, indirect calls, task spawn, and unreachable stay on their own
        // templates; task spawn needs a synthesized thunk-address slot and a
        // module-level function ordinal that the single-function translator
        // cannot provide.
        return zc::none;
    }
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(blockId), zc::mv(statements),
                          zc::mv(ZC_REQUIRE_NONNULL(terminator))));
  }

  zc::Vector<Local> parameters;
  for (size_t i = 0; i < parameterCount; ++i) {
    parameters.add(Local(function.locals[i].id.ordinal(), slotCarriers[i]));
  }
  zc::Vector<Local> locals;
  for (size_t i = parameterCount; i < function.locals.size(); ++i) {
    locals.add(Local(function.locals[i].id.ordinal(), slotCarriers[i]));
  }

  // A parameter-free body folds to the reserved no-argument `zom.module_init`
  // entry the runtime `_start` calls, so it runs natively; a parameterized
  // body keeps the index-independent `zom.general` symbol and stays
  // object-only, exactly like the overwrite family.
  zc::String symbol = zc::heapString(parameterCount == 0 ? "zom.module_init" : "zom.general");
  zc::Vector<Function> functions;
  functions.add(Function(function.owner, zc::mv(symbol), ZC_REQUIRE_NONNULL(resultCarrier),
                         zc::mv(parameters), zc::mv(locals), zc::mv(blocks)));
  return Module(zc::mv(functions));
}

zc::Maybe<Module> MirToLirLowering::lowerCallModuleWithArithmeticCallee(
    const mir::MirFunction& caller, const mir::MirFunction& callee,
    const type::SemanticTypeStore& semanticTypes) {
  // Callee: P leading parameters (P is one or two, the call-argument cap), one
  // result local, a single block of
  //   StorageLive(result); Assign(result = <leaf> <op> <leaf>); Return(result)
  // where a leaf is one of the callee's parameters or a scalar constant. The
  // carrier may be any scalar, so an f64 `x + 1.0` callee lowers exactly like an
  // i32 one, and `a + b` over two parameters lowers like `x + 1`.
  if (callee.kind != mir::MirFunctionKind::Function || callee.blocks.size() != 1) {
    return zc::none;
  }
  size_t calleeParameterCount = 0;
  while (calleeParameterCount < callee.locals.size() &&
         callee.locals[calleeParameterCount].kind == mir::MirLocalKind::Parameter) {
    ++calleeParameterCount;
  }
  if (calleeParameterCount < 1 || calleeParameterCount > kMaxCallArguments ||
      callee.locals.size() != calleeParameterCount + 1) {
    return zc::none;
  }
  for (size_t p = 0; p < calleeParameterCount; ++p) {
    if (callee.locals[p].type != callee.resultType) { return zc::none; }
  }
  const auto& calleeResultLocal = callee.locals[calleeParameterCount];
  if (calleeResultLocal.type != callee.resultType) { return zc::none; }
  auto carrier = scalarCarrierFor(callee.resultType, semanticTypes);
  if (carrier == zc::none) { return zc::none; }
  const auto carrierValue = ZC_REQUIRE_NONNULL(carrier);

  const auto& calleeBlock = callee.blocks[0];
  if (calleeBlock.statements.size() != 2 ||
      calleeBlock.statements[0].kind() != mir::MirStatementKind::StorageLive ||
      calleeBlock.statements[0].storageLocal() != calleeResultLocal.id ||
      calleeBlock.statements[1].kind() != mir::MirStatementKind::Assign ||
      calleeBlock.terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& computeAssign = calleeBlock.statements[1].assignmentValue();
  if (computeAssign.destination.local() != calleeResultLocal.id ||
      computeAssign.destination.projections().size() != 0 ||
      computeAssign.initialization != mir::MirInitializationKind::Initialize ||
      computeAssign.value.kind() != mir::MirRvalueKind::Arithmetic) {
    return zc::none;
  }
  const auto& arithmetic = computeAssign.value.arithmeticValue();
  auto op = lirArithmeticOpFor(arithmetic, semanticTypes);
  if (op == zc::none || arithmetic.resultType != callee.resultType) { return zc::none; }
  // Both operands are leaves: one of the callee's parameters or a constant of
  // the callee's carrier. A projected place or a result/local read is outside
  // the slice.
  auto calleeLeaf = [&](const mir::MirOperand& operand) -> zc::Maybe<Operand> {
    if (operand.kind() == mir::MirOperandKind::Constant) {
      return lirOperandFor(operand, carrierValue);
    }
    if (operand.place().projections().size() != 0) { return zc::none; }
    for (size_t p = 0; p < calleeParameterCount; ++p) {
      if (callee.locals[p].id == operand.place().local()) {
        return Operand::localUse(operand.place().local().ordinal());
      }
    }
    return zc::none;
  };
  auto left = calleeLeaf(arithmetic.left);
  auto right = calleeLeaf(arithmetic.right);
  if (left == zc::none || right == zc::none) { return zc::none; }
  const auto& calleeReturn = calleeBlock.terminator.returnValue().value;
  if (calleeReturn == zc::none) { return zc::none; }
  bool calleeReturnsResult = false;
  ZC_IF_SOME(value, calleeReturn) {
    calleeReturnsResult = value.kind() != mir::MirOperandKind::Constant &&
                          value.place().local() == calleeResultLocal.id &&
                          value.place().projections().size() == 0;
  }
  if (!calleeReturnsResult) { return zc::none; }

  // Caller: P leading parameter locals then a Temporary and a FunctionResult, two
  // blocks (entry StorageLive(T) + Call(dest=T), continuation stores R from T and
  // returns R). One call argument, a leading parameter or a constant.
  if (caller.kind != mir::MirFunctionKind::Function || caller.blocks.size() != 2 ||
      caller.locals.size() < 1 || caller.resultType != callee.resultType) {
    return zc::none;
  }
  size_t callerParameterCount = 0;
  while (callerParameterCount < caller.locals.size() &&
         caller.locals[callerParameterCount].kind == mir::MirLocalKind::Parameter) {
    ++callerParameterCount;
  }
  // Two caller spellings: `return inc(41);` yields a Temporary plus a
  // FunctionResult; `let x = inc(41); return x;` yields one UserLocal that the
  // call writes and the continuation returns directly.
  if (caller.locals.size() == callerParameterCount + 1) {
    const auto& onlyLocal = caller.locals[callerParameterCount];
    if (onlyLocal.kind != mir::MirLocalKind::UserLocal || onlyLocal.type != caller.resultType) {
      return zc::none;
    }
  } else if (caller.locals.size() != callerParameterCount + 2) {
    return zc::none;
  }
  const bool singleResultSpelling = caller.locals.size() == callerParameterCount + 1;
  const auto& temporaryLocal = caller.locals[callerParameterCount];
  const auto& resultLocal =
      caller.locals[singleResultSpelling ? callerParameterCount : callerParameterCount + 1];
  if (singleResultSpelling) {
    if (temporaryLocal.type != caller.resultType) { return zc::none; }
  } else if (temporaryLocal.kind != mir::MirLocalKind::Temporary ||
             resultLocal.kind != mir::MirLocalKind::FunctionResult ||
             temporaryLocal.type != caller.resultType || resultLocal.type != caller.resultType) {
    return zc::none;
  }
  const auto& callerEntry = caller.blocks[0];
  const auto* continuation = mir::findCallContinuation(caller, callerEntry);
  if (continuation == nullptr ||
      continuation->terminator.kind() != mir::MirTerminatorKind::Return) {
    return zc::none;
  }
  const auto& call = callerEntry.terminator.callValue();
  if (callerEntry.terminator.kind() != mir::MirTerminatorKind::Call ||
      call.arguments.size() != calleeParameterCount || call.destination.projections().size() != 0 ||
      call.destination.local() != temporaryLocal.id || call.normalTarget != continuation->id ||
      call.unwindTarget != zc::none || !call.callee.isSourceFor(callee.owner)) {
    return zc::none;
  }
  if (callerEntry.statements.size() != 1 ||
      callerEntry.statements[0].kind() != mir::MirStatementKind::StorageLive ||
      callerEntry.statements[0].storageLocal() != temporaryLocal.id) {
    return zc::none;
  }
  const auto& callReturn = continuation->terminator.returnValue().value;
  if (callReturn == zc::none) { return zc::none; }
  bool returnsResultLocal = false;
  ZC_IF_SOME(value, callReturn) {
    returnsResultLocal = value.kind() != mir::MirOperandKind::Constant &&
                         value.place().local() == resultLocal.id &&
                         value.place().projections().size() == 0;
  }
  if (!returnsResultLocal) { return zc::none; }
  // The single-result spelling writes the call straight into the local that the
  // continuation returns, so the continuation carries no move.
  if (singleResultSpelling) {
    if (!continuation->statements.empty()) { return zc::none; }
  } else {
    if (continuation->statements.size() != 3 ||
        continuation->statements[0].kind() != mir::MirStatementKind::StorageLive ||
        continuation->statements[0].storageLocal() != resultLocal.id ||
        continuation->statements[1].kind() != mir::MirStatementKind::Assign ||
        continuation->statements[2].kind() != mir::MirStatementKind::StorageDead ||
        continuation->statements[2].storageLocal() != temporaryLocal.id) {
      return zc::none;
    }
    const auto& moveAssign = continuation->statements[1].assignmentValue();
    if (moveAssign.initialization != mir::MirInitializationKind::Initialize ||
        moveAssign.destination.local() != resultLocal.id ||
        moveAssign.destination.projections().size() != 0 ||
        moveAssign.value.kind() != mir::MirRvalueKind::Use ||
        moveAssign.value.useValue().operand.kind() != mir::MirOperandKind::Move ||
        moveAssign.value.useValue().operand.place().local() != temporaryLocal.id ||
        moveAssign.value.useValue().operand.place().projections().size() != 0) {
      return zc::none;
    }
  }
  // Each argument is a scalar constant or a use of one of the *caller's*
  // leading parameter slots. The slot is resolved against the caller, not the
  // callee: the two ordinal spaces are independent.
  zc::Vector<Operand> argumentOperands;
  for (const auto& argument : call.arguments) {
    zc::Maybe<Operand> argumentOperand;
    if (argument.kind() == mir::MirOperandKind::Constant) {
      if (argument.constantValue().type != callee.resultType) { return zc::none; }
      argumentOperand = lirOperandFor(argument, carrierValue);
    } else {
      if (argument.place().projections().size() != 0) { return zc::none; }
      bool namesCallerParameter = false;
      for (size_t p = 0; p < callerParameterCount; ++p) {
        if (caller.locals[p].id == argument.place().local() &&
            caller.locals[p].type == callee.resultType) {
          namesCallerParameter = true;
          break;
        }
      }
      if (!namesCallerParameter) { return zc::none; }
      argumentOperand = Operand::localUse(argument.place().local().ordinal());
    }
    if (argumentOperand == zc::none) { return zc::none; }
    argumentOperands.add(zc::mv(ZC_ASSERT_NONNULL(argumentOperand)));
  }

  auto callerEntryId = LirBlockId::fromOrdinal(1);
  auto callerContId = LirBlockId::fromOrdinal(2);
  auto calleeEntryId = LirBlockId::fromOrdinal(1);
  if (callerEntryId == zc::none || callerContId == zc::none || calleeEntryId == zc::none) {
    return zc::none;
  }

  zc::Vector<Function> functions;
  {
    zc::Vector<BasicBlock> callerBlocks;
    zc::Vector<Statement> entryStatements;
    auto callTerminator =
        Terminator::callFunction(/*calleeIndex=*/1, temporaryLocal.id.ordinal(),
                                 zc::mv(argumentOperands), ZC_REQUIRE_NONNULL(callerContId));
    if (callTerminator == zc::none) { return zc::none; }
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerEntryId), zc::mv(entryStatements),
                                ZC_REQUIRE_NONNULL(zc::mv(callTerminator))));
    zc::Vector<Statement> continuationStatements;
    if (!singleResultSpelling) {
      continuationStatements.add(Statement::assign(resultLocal.id.ordinal(),
                                                   Operand::localUse(temporaryLocal.id.ordinal())));
    }
    callerBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(callerContId), zc::mv(continuationStatements),
                                Terminator::returnLocal(resultLocal.id.ordinal())));
    zc::Vector<Local> parameters;
    for (size_t p = 0; p < callerParameterCount; ++p) {
      auto parameterCarrier = scalarCarrierFor(caller.locals[p].type, semanticTypes);
      if (parameterCarrier == zc::none) { return zc::none; }
      parameters.add(Local(caller.locals[p].id.ordinal(), ZC_REQUIRE_NONNULL(parameterCarrier)));
    }
    zc::Vector<Local> locals;
    locals.add(Local(temporaryLocal.id.ordinal(), carrierValue));
    if (!singleResultSpelling) { locals.add(Local(resultLocal.id.ordinal(), carrierValue)); }
    functions.add(Function(caller.owner, moduleEntrySymbol(callerParameterCount), carrierValue,
                           zc::mv(parameters), zc::mv(locals), zc::mv(callerBlocks)));
  }
  {
    zc::Vector<Statement> calleeStatements;
    calleeStatements.add(
        Statement::arithmetic(calleeResultLocal.id.ordinal(), ZC_REQUIRE_NONNULL(op),
                              zc::mv(ZC_REQUIRE_NONNULL(left)), zc::mv(ZC_REQUIRE_NONNULL(right))));
    zc::Vector<BasicBlock> calleeBlocks;
    calleeBlocks.add(BasicBlock(ZC_REQUIRE_NONNULL(calleeEntryId), zc::mv(calleeStatements),
                                Terminator::returnLocal(calleeResultLocal.id.ordinal())));
    zc::Vector<Local> parameters;
    for (size_t p = 0; p < calleeParameterCount; ++p) {
      parameters.add(Local(callee.locals[p].id.ordinal(), carrierValue));
    }
    zc::Vector<Local> locals;
    locals.add(Local(calleeResultLocal.id.ordinal(), carrierValue));
    functions.add(Function(callee.owner, zc::heapString("zom.callee"), carrierValue,
                           zc::mv(parameters), zc::mv(locals), zc::mv(calleeBlocks)));
  }
  return Module(zc::mv(functions));
}

}  // namespace zomlang::compiler::lir
