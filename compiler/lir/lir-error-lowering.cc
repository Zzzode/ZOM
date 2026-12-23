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

#include "compiler/lir/lir-function-lowerer-internal.h"
#include "compiler/lir/mir-to-lir-internal.h"
#include "compiler/type/error-union-type.h"
#include "compiler/type/semantic-type-data.h"

namespace zomlang::compiler::lir::detail {
namespace {

using checker::signature::CallableSignature;
using type::semantic::FunctionTypeData;
// A function pointer supplies the complete role, including the residual set.
// Its destination must describe exactly that set even after layout erasure.
bool matchesRole(const type::SemanticTypeStore& types, SemanticTypeId destination,
                 SemanticTypeId success, SemanticTypeId raises) {
  auto actual = type::semantic::errorUnionShapeOfType(types, destination, success);
  auto expected = type::semantic::flattenErrorUnionShape(types, success, raises);
  if (actual == zc::none || expected == zc::none) return false;
  const auto& left = ZC_ASSERT_NONNULL(actual).residuals;
  const auto& right = ZC_ASSERT_NONNULL(expected).residuals;
  if (left.size() != right.size()) return false;
  for (size_t i = 0; i < left.size(); ++i) {
    if (left[i].type != right[i].type) return false;
  }
  return true;
}

}  // namespace

zc::Maybe<ValueType> ModuleLowerer::errorUnionCarrierFor(SemanticTypeId valueType,
                                                         SemanticTypeId successType) {
  const ErrorUnionRole role{valueType, successType};
  ZC_IF_SOME(found, errorUnionCarriers.find(role)) { return found.carrier; }
  auto shape = type::semantic::errorUnionShapeOfType(types, valueType, successType);
  if (shape == zc::none) { return zc::none; }
  zc::Vector<Field> fields;
  fields.add(Field{{}, successType});
  for (const auto& residual : ZC_ASSERT_NONNULL(shape).residuals) {
    fields.add(Field{{}, residual.type});
  }
  auto carrier = aggregateCarrier(fields.asPtr(), true);
  if (carrier == zc::none) { return zc::none; }
  ErrorUnionCarrier record{ZC_ASSERT_NONNULL(carrier), {}, {}};
  uint32_t nextField = 1;
  const auto addPayload = [&](SemanticTypeId type) {
    auto resolved = this->carrier(type);
    if (resolved == zc::none) return false;
    if (ZC_ASSERT_NONNULL(resolved).kind() == ValueTypeKind::Unit) {
      record.payloadFields.add(kZeroSizedFieldIndex);
    } else {
      record.payloadFields.add(nextField++);
    }
    return true;
  };
  if (!addPayload(successType)) { return zc::none; }
  for (const auto& residual : ZC_ASSERT_NONNULL(shape).residuals) {
    record.residuals.add(residual.type);
    if (!addPayload(residual.type)) { return zc::none; }
  }
  errorUnionCarriers.insert(role, zc::mv(record));
  auto& successes = errorUnionSuccesses.findOrCreate(
      valueType, [&]() { return decltype(errorUnionSuccesses)::Entry{valueType, {}}; });
  successes.add(successType);
  return carrier;
}

zc::Maybe<uint32_t> ModuleLowerer::unionAlternativeTag(SemanticTypeId unionType,
                                                       SemanticTypeId alternative) const {
  ZC_IF_SOME(successes, errorUnionSuccesses.find(unionType)) {
    if (successes.size() != 1) return zc::none;
    const auto success = successes[0];
    auto shape = type::semantic::errorUnionShapeOfType(types, unionType, success);
    if (shape == zc::none) return zc::none;
    if (alternative == success) return uint32_t{0};
    return ZC_ASSERT_NONNULL(shape).tagFor(alternative);
  }
  return zc::none;
}

bool ModuleLowerer::discoverErrorUnionRoles() {
  for (auto& owner : callables) {
    const auto& body = owner.body;
    ZC_IF_SOME(declaration, signature(body.owner)) {
      ZC_IF_SOME(contract, declaration.payload.variant().tryGet<CallableSignature>()) {
        if (contract.raises != zc::none && owner.instance == zc::none) {
          if (contract.abi == checker::signature::ExternAbi::Cdecl ||
              !matchesRole(types, body.resultType, contract.success,
                           ZC_ASSERT_NONNULL(contract.raises))) {
            return false;
          }
          owner.resultSuccess = contract.success;
        }
      }
    }
    // Concrete MIR also supplies the role for specialized bodies.
    for (const auto& block : body.blocks) {
      for (const auto& statement : block.statements) {
        if (statement.kind() != mir::MirStatementKind::Assign) continue;
        const auto& assignment = statement.assignmentValue();
        if (assignment.value.kind() != mir::MirRvalueKind::ErrorUnion) continue;
        const auto& value = assignment.value.errorUnionValue();
        if (errorUnionCarrierFor(value.unionType, value.successType) == zc::none) return false;
        if (value.unionType != body.resultType) continue;
        if (owner.resultSuccess.isValid() && owner.resultSuccess != value.successType) return false;
        owner.resultSuccess = value.successType;
      }
      if (block.terminator.kind() == mir::MirTerminatorKind::CodePointerCall) {
        const auto& call = block.terminator.codePointerCallValue();
        ZC_IF_SOME(data, typeData(operandType(call.function))) {
          if (!data.is<FunctionTypeData>()) continue;
          const auto& function = data.get<FunctionTypeData>();
          if (function.raises == zc::none) continue;
          const auto destination = call.destination.resultType();
          if (function.parameters.size() != call.arguments.size() ||
              !matchesRole(types, destination, function.success,
                           ZC_ASSERT_NONNULL(function.raises)) ||
              errorUnionCarrierFor(destination, function.success) == zc::none)
            return false;
        }
      }
    }
    if (owner.resultSuccess.isValid()) {
      if (body.sourceDefinitionKind == identity::DefinitionKind::Closure ||
          body.sourceDefinitionKind == identity::DefinitionKind::Destructor)
        return false;
      owner.resultCarrier = errorUnionCarrierFor(body.resultType, owner.resultSuccess);
      if (owner.resultCarrier == zc::none) return false;
    }
  }
  for (auto& owner : callables) {
    if (!owner.resultSuccess.isValid()) owner.resultCarrier = carrier(owner.result);
  }
  return true;
}

bool FunctionLowerer::resolveLocalCarriers(SemanticTypeId resultSuccess) {
  // Keep semantic roles through copies. Different types (e.g. i32 and u32)
  // can intern to exactly the same physical layout.
  const auto assign = [&](uint32_t ordinal, SemanticTypeId type, SemanticTypeId success) {
    if (ordinal == 0 || ordinal > source.locals.size() || source.locals[ordinal - 1].type != type)
      return false;
    ZC_IF_SOME(existing, localSuccesses.find(ordinal)) { return existing == success; }
    localSuccesses.insert(ordinal, success);
    return true;
  };
  if (resultSuccess.isValid()) {
    for (const auto& local : source.locals) {
      if (local.kind == mir::MirLocalKind::FunctionResult &&
          !assign(local.id.ordinal(), source.resultType, resultSuccess))
        return false;
    }
  }
  struct Copy final {
    uint32_t from;
    uint32_t to;
    SemanticTypeId type;
  };
  zc::Vector<Copy> copies;
  for (const auto& block : source.blocks) {
    for (const auto& statement : block.statements) {
      if (statement.kind() != mir::MirStatementKind::Assign) continue;
      const auto& assignment = statement.assignmentValue();
      if (assignment.destination.projections().size() != 0) continue;
      const auto ordinal = assignment.destination.local().ordinal();
      const auto& value = assignment.value;
      if (value.kind() == mir::MirRvalueKind::ErrorUnion) {
        const auto& construction = value.errorUnionValue();
        if (!assign(ordinal, construction.unionType, construction.successType)) return false;
      } else if (value.kind() == mir::MirRvalueKind::Use) {
        const auto& input = value.useValue().operand;
        if (input.kind() != mir::MirOperandKind::Constant &&
            input.place().projections().size() == 0 &&
            module.isTagged(input.place().resultType())) {
          copies.add(Copy{input.place().local().ordinal(), ordinal, input.place().resultType()});
        }
      }
    }
    const auto& edge = block.terminator;
    if (edge.kind() == mir::MirTerminatorKind::Call) {
      const auto& call = edge.callValue();
      ZC_IF_SOME(index, module.callable(call.callee)) {
        const auto& callee = module.callables[index];
        if (callee.resultSuccess.isValid() &&
            (call.destination.projections().size() != 0 ||
             !assign(call.destination.local().ordinal(), callee.result, callee.resultSuccess)))
          return false;
      }
    } else if (edge.kind() == mir::MirTerminatorKind::CodePointerCall) {
      const auto& call = edge.codePointerCallValue();
      ZC_IF_SOME(data, module.typeData(operandType(call.function))) {
        if (!data.is<FunctionTypeData>()) continue;
        const auto& signature = data.get<FunctionTypeData>();
        if (signature.raises != zc::none &&
            !assign(call.destination.local().ordinal(), call.destination.resultType(),
                    signature.success))
          return false;
      }
    }
  }
  size_t previous;
  do {
    previous = localSuccesses.size();
    for (const auto& copy : copies) {
      ZC_IF_SOME(success, localSuccesses.find(copy.from)) {
        if (!assign(copy.to, copy.type, success)) return false;
      }
    }
  } while (previous != localSuccesses.size());
  return true;
}

}  // namespace zomlang::compiler::lir::detail
