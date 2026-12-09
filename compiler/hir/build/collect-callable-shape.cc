// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/ast/generated/node-traverse.h"
#include "compiler/basic/sort.h"
#include "compiler/hir/build/collect-callable-body-internal.h"
#include "compiler/hir/build/hir-build-context.h"
#include "compiler/identity/key/definition-key.h"
#include "compiler/type/semantic-type-data.h"

namespace zomlang::compiler::hir::detail {

namespace {

/// Compiler-generated conjunction: every Maybe argument is zc::none.
/// Replaces hand-written 10+ field `== zc::none` chains in shape guards.
template <typename... Ts>
constexpr bool allNone(const Ts&... maybes) {
  return (... && (maybes == zc::none));
}

/// Compiler-generated conjunction: every Vector argument is empty.
template <typename... Ts>
constexpr bool allEmpty(const Ts&... vectors) {
  return (... && (vectors.size() == 0));
}

}  // namespace

zc::OneOf<PendingFunctionShape, HirBuildResult> HirBuildContext::CallableBodyCollector::selectShape(
    LoopFacts& loops) {
  // Shared carrier-clear predicates, mirroring the guard chain.
  const bool callFieldsClear =
      allEmpty(localWrites, localWriteValues) &&
      allNone(localFieldProjection, parameterReborrow, localBorrow, statementReceiverCall,
              statementReceiverReference, comparisonReturn, loops.loopBodyReturn,
              loops.comparisonLoopBodyReturn, unsafeBlockSpan);
  const bool borrowCarriersClear =
      allNone(call, receiverCall, aggregate, localReference, localFieldProjection, comparisonReturn,
              loops.loopBodyReturn, loops.comparisonLoopBodyReturn) &&
      allEmpty(localWrites, localWriteValues);
  // By-value struct parameter field return.
  if (byValueParameterField && parameterFieldProjection != zc::none &&
      allNone(methodReceiver, parameterFieldWrite, statementReceiverCall,
              statementReceiverReference, literal, call, receiverCall, local, aggregate,
              localReference, localFieldProjection, parameterReference, parameterReborrow,
              localBorrow, comparisonReturn, loops.loopBodyReturn, loops.comparisonLoopBodyReturn,
              receiverFieldArithmetic, receiverSelfCall, unsafeBlockSpan) &&
      allEmpty(localWrites, localWriteValues)) {
    return PendingFunctionShape(
        ByValueParameterFieldReturn{zc::mv(ZC_ASSERT_NONNULL(parameterFieldProjection))});
  }
  // Receiver field write return.
  if (parameterFieldProjection != zc::none && methodReceiver != zc::none &&
      parameterFieldWrite != zc::none && parameterFieldWriteLiteral != zc::none &&
      allNone(literal, call, receiverCall, local, aggregate, localReference, localFieldProjection,
              parameterReference, statementReceiverCall, statementReceiverReference,
              parameterReborrow, localBorrow, comparisonReturn, loops.loopBodyReturn,
              loops.comparisonLoopBodyReturn, unsafeBlockSpan) &&
      allEmpty(localWrites, localWriteValues)) {
    return PendingFunctionShape(
        ReceiverFieldWriteReturn{zc::mv(ZC_ASSERT_NONNULL(parameterFieldProjection)),
                                 zc::mv(ZC_ASSERT_NONNULL(parameterFieldWrite)),
                                 zc::mv(ZC_ASSERT_NONNULL(parameterFieldWriteLiteral))});
  }
  // Receiver field return.
  if (parameterFieldProjection != zc::none && methodReceiver != zc::none &&
      parameterFieldWrite == zc::none &&
      allNone(statementReceiverCall, statementReceiverReference, literal, call, receiverCall, local,
              aggregate, localReference, localFieldProjection, parameterReference,
              parameterReborrow, localBorrow, comparisonReturn, loops.loopBodyReturn,
              loops.comparisonLoopBodyReturn, unsafeBlockSpan) &&
      allEmpty(localWrites, localWriteValues)) {
    return PendingFunctionShape(
        ReceiverFieldReturn{zc::mv(ZC_ASSERT_NONNULL(parameterFieldProjection))});
  }
  // Scalar leaf family: bare literal/parameter return, single
  // initialized local return, or a static length return.
  const bool hasScalarLeaf = (literal != zc::none) != (parameterReference != zc::none);
  const bool onlyScalarReturn =
      allNone(local, call, receiverCall, aggregate, localReference, localFieldProjection,
              parameterReborrow, localBorrow, comparisonReturn, loops.loopBodyReturn,
              loops.comparisonLoopBodyReturn, loops.forLoopReturn, unsafeBlockSpan) &&
      allEmpty(localWrites, localWriteValues);
  const bool singleInitializedLocal =
      !shape.isConditionalLocalWrite && local != zc::none &&
      ZC_ASSERT_NONNULL(local).initializer != zc::none && localReference != zc::none &&
      allNone(call, receiverCall, aggregate, localFieldProjection, parameterReborrow, localBorrow,
              comparisonReturn, loops.loopBodyReturn, loops.comparisonLoopBodyReturn,
              unsafeBlockSpan) &&
      allEmpty(localWrites, localWriteValues);
  const bool staticLengthLocal =
      !shape.isConditionalLocalWrite && local != zc::none &&
      ZC_ASSERT_NONNULL(local).initializer != zc::none && returnsStaticLength &&
      allNone(call, receiverCall, aggregate, localFieldProjection, parameterReborrow, localBorrow,
              comparisonReturn, loops.loopBodyReturn, loops.comparisonLoopBodyReturn,
              unsafeBlockSpan) &&
      allEmpty(localWrites, localWriteValues);
  if (hasScalarLeaf && onlyScalarReturn) {
    if (literal != zc::none) {
      return PendingFunctionShape(ScalarLiteralReturn{zc::mv(ZC_ASSERT_NONNULL(literal))});
    }
    return PendingFunctionShape(
        ParameterReferenceReturn{zc::mv(ZC_ASSERT_NONNULL(parameterReference))});
  }
  if (hasScalarLeaf && singleInitializedLocal) {
    return PendingFunctionShape(LocalReturn{zc::mv(ZC_ASSERT_NONNULL(local)), zc::mv(literal),
                                            zc::mv(parameterReference),
                                            zc::mv(ZC_ASSERT_NONNULL(localReference))});
  }
  if (hasScalarLeaf && staticLengthLocal) {
    return PendingFunctionShape(
        StaticLengthReturn{zc::mv(ZC_ASSERT_NONNULL(local)), zc::mv(ZC_ASSERT_NONNULL(literal))});
  }
  // Comparison return (bare binary, no local).
  if (comparisonReturn != zc::none &&
      allNone(literal, call, receiverCall, aggregate, local, localReference, localFieldProjection,
              parameterReference, parameterReborrow, localBorrow, loops.loopBodyReturn,
              loops.comparisonLoopBodyReturn, unsafeBlockSpan) &&
      allEmpty(localWrites, localWriteValues)) {
    return PendingFunctionShape(ComparisonReturn{zc::mv(ZC_ASSERT_NONNULL(comparisonReturn))});
  }
  // Primitive unary return (comparison + local + literal). The desugar
  // flag is the discriminator: a synthetic operand exists only on that
  // arm, so the explicit binary spelling must not fall through to it.
  if (comparisonReturn != zc::none && ZC_ASSERT_NONNULL(comparisonReturn).isUnaryDesugar &&
      local != zc::none && localReference == zc::none && literal != zc::none &&
      allNone(call, receiverCall, aggregate, localFieldProjection, parameterReference,
              parameterReborrow, localBorrow, loops.loopBodyReturn, loops.comparisonLoopBodyReturn,
              unsafeBlockSpan) &&
      allEmpty(localWrites, localWriteValues)) {
    return PendingFunctionShape(PrimitiveUnaryReturn{zc::mv(ZC_ASSERT_NONNULL(comparisonReturn)),
                                                     zc::mv(ZC_ASSERT_NONNULL(local)),
                                                     zc::mv(literal)});
  }
  // Primitive binary return: both operands are real source nodes. The
  // carried literal is the local binding's initializer, the same field
  // the unary carrier uses; `isUnaryDesugar` is what tells the two apart.
  if (comparisonReturn != zc::none && !ZC_ASSERT_NONNULL(comparisonReturn).isUnaryDesugar &&
      local != zc::none && localReference == zc::none && literal != zc::none &&
      allNone(call, receiverCall, aggregate, localFieldProjection, parameterReference,
              parameterReborrow, localBorrow, loops.loopBodyReturn, loops.comparisonLoopBodyReturn,
              unsafeBlockSpan) &&
      allEmpty(localWrites, localWriteValues)) {
    return PendingFunctionShape(PrimitiveBinaryReturn{zc::mv(ZC_ASSERT_NONNULL(comparisonReturn)),
                                                      zc::mv(ZC_ASSERT_NONNULL(local)),
                                                      zc::mv(literal)});
  }
  // Receiver field arithmetic return.
  if (receiverFieldArithmetic != zc::none &&
      allNone(literal, call, receiverCall, receiverSelfCall, local, aggregate, localReference,
              localFieldProjection, parameterFieldProjection, parameterReference, parameterReborrow,
              localBorrow, comparisonReturn, loops.loopBodyReturn, loops.comparisonLoopBodyReturn,
              parameterFieldWrite, parameterFieldWriteLiteral, unsafeBlockSpan) &&
      allEmpty(localWrites, localWriteValues)) {
    return PendingFunctionShape(
        ReceiverFieldArithmeticReturn{zc::mv(ZC_ASSERT_NONNULL(receiverFieldArithmetic))});
  }
  // Enum construction return.
  if (aggregate != zc::none && aggregateIsEnumConstruction && local == zc::none &&
      allNone(call, receiverCall, literal, parameterReference, localReference, localFieldProjection,
              parameterFieldProjection, parameterReborrow, localBorrow, comparisonReturn,
              loops.loopBodyReturn, loops.comparisonLoopBodyReturn, loops.forLoopReturn,
              loops.forLoopAccumulatorReturn, loops.nestedForLoopAccumulatorReturn,
              loops.forInLoopAccumulatorReturn, parameterFieldWrite, parameterFieldWriteLiteral,
              receiverSelfCall, receiverFieldArithmetic, statementReceiverCall,
              statementReceiverReference, unsafeBlockSpan) &&
      allEmpty(localWrites, localWriteValues) && !byValueParameterField) {
    return PendingFunctionShape(EnumConstructionReturn{zc::mv(ZC_ASSERT_NONNULL(aggregate))});
  }
  // Direct aggregate construction return (non-existential, non-enum).
  if (aggregate != zc::none && !aggregateIsEnumConstruction && returnErasure == zc::none &&
      local == zc::none &&
      allNone(call, receiverCall, literal, parameterReference, localReference, localFieldProjection,
              parameterFieldProjection, parameterReborrow, localBorrow, comparisonReturn,
              loops.loopBodyReturn, loops.comparisonLoopBodyReturn, loops.forLoopReturn,
              loops.forLoopAccumulatorReturn, loops.nestedForLoopAccumulatorReturn,
              loops.forInLoopAccumulatorReturn, parameterFieldWrite, parameterFieldWriteLiteral,
              receiverSelfCall, receiverFieldArithmetic, statementReceiverCall,
              statementReceiverReference, unsafeBlockSpan) &&
      allEmpty(localWrites, localWriteValues) && !byValueParameterField) {
    return PendingFunctionShape(AggregateReturn{zc::mv(ZC_ASSERT_NONNULL(aggregate))});
  }
  // Existential aggregate construction return.
  if (aggregate != zc::none && returnErasure != zc::none && !aggregateIsEnumConstruction &&
      local == zc::none &&
      allNone(call, receiverCall, literal, parameterReference, localReference, localFieldProjection,
              parameterFieldProjection, parameterReborrow, localBorrow, comparisonReturn,
              loops.loopBodyReturn, loops.comparisonLoopBodyReturn, loops.forLoopReturn,
              loops.forLoopAccumulatorReturn, loops.nestedForLoopAccumulatorReturn,
              loops.forInLoopAccumulatorReturn, parameterFieldWrite, parameterFieldWriteLiteral,
              receiverSelfCall, receiverFieldArithmetic, statementReceiverCall,
              statementReceiverReference, unsafeBlockSpan) &&
      allEmpty(localWrites, localWriteValues) && !byValueParameterField) {
    return PendingFunctionShape(ExistentialReturn{zc::mv(ZC_ASSERT_NONNULL(aggregate)),
                                                  zc::mv(ZC_ASSERT_NONNULL(returnErasure))});
  }
  // Aggregate field projection return.
  if (local != zc::none && ZC_ASSERT_NONNULL(local).initializer != zc::none &&
      aggregate != zc::none && localFieldProjection != zc::none && localReference != zc::none &&
      allNone(call, receiverCall, literal, parameterReference, parameterReborrow, localBorrow,
              comparisonReturn, loops.loopBodyReturn, loops.comparisonLoopBodyReturn,
              unsafeBlockSpan) &&
      allEmpty(localWrites, localWriteValues)) {
    return PendingFunctionShape(AggregateFieldProjectionReturn{
        zc::mv(ZC_ASSERT_NONNULL(aggregate)), zc::mv(ZC_ASSERT_NONNULL(local)),
        zc::mv(ZC_ASSERT_NONNULL(localFieldProjection)),
        zc::mv(ZC_ASSERT_NONNULL(localReference))});
  }
  // Conditional-local-write definite-assignment diamond:
  // `let v: T; if (c) { v = a; } else { v = b; } return v;`, or the same
  // diamond over a binding that already holds a value
  // (`mut v: T = 10; if (v < 20) { v = a; } else { v = b; } return v;`),
  // where both arm writes are per-path Overwrite. The flat write list is
  // empty either way (the arm writes are nested in the IfStmt and carried
  // on dedicated shape fields), so it cannot reach the flat
  // LocalWriteReturn guard. This transaction lowers literal/parameter arm
  // values and a bare-bool-parameter or foldable scalar-comparison
  // condition; any other admitted-but-unlowered leaf falls through to the
  // capability drain (ZOM4099), never an incident.
  if (shape.isConditionalLocalWrite && local != zc::none && localReference != zc::none &&
      localWrites.size() == 0 && localWriteValues.size() == 0 &&
      allNone(call, receiverCall, aggregate, localFieldProjection, parameterReborrow, localBorrow,
              comparisonReturn, loops.loopBodyReturn, loops.comparisonLoopBodyReturn,
              unsafeBlockSpan)) {
    return collectConditionalLocalWrite();
  }
  // Local write return.
  if (local != zc::none && localWrites.size() != 0 &&
      localWrites.size() == localWriteValues.size() && localReference != zc::none &&
      allNone(call, receiverCall, aggregate, localFieldProjection, parameterReborrow, localBorrow,
              comparisonReturn, loops.loopBodyReturn, loops.comparisonLoopBodyReturn,
              unsafeBlockSpan)) {
    bool writesArePlain = true;
    for (const auto& write : localWrites) {
      if (write.field != zc::none) writesArePlain = false;
    }
    const bool bindingInitialized = ZC_ASSERT_NONNULL(local).initializer != zc::none;
    const bool initializerIsLiteral = literal != zc::none && parameterReference == zc::none;
    const bool initializerIsParameter = literal == zc::none && parameterReference != zc::none;
    // An initializer-less binding is initialized by its first write.
    // Slice 1 admits only scalar (literal/parameter) write values on that
    // path; a binary write would read the uninitialized target and stays
    // on the fail-closed GenericShape drain.
    bool lateWritesAreScalar = false;
    if (!bindingInitialized) {
      lateWritesAreScalar = true;
      for (const auto& writeValue : localWriteValues) {
        if (writeValue.literal == zc::none && writeValue.parameter == zc::none) {
          lateWritesAreScalar = false;
          break;
        }
      }
    }
    const bool literalInitializerFamily = bindingInitialized && initializerIsLiteral;
    const bool parameterInitializerFamily = bindingInitialized && initializerIsParameter;
    const bool lateInitializerFamily = !bindingInitialized && lateWritesAreScalar;
    if (writesArePlain &&
        (literalInitializerFamily || parameterInitializerFamily || lateInitializerFamily)) {
      return PendingFunctionShape(LocalWriteReturn{zc::mv(ZC_ASSERT_NONNULL(local)),
                                                   zc::mv(literal), zc::mv(parameterReference),
                                                   zc::mv(localWrites), zc::mv(localWriteValues),
                                                   zc::mv(ZC_ASSERT_NONNULL(localReference))});
    }
  }
  // Local field projection return (aggregate field-write family).
  if (local != zc::none && localWrites.size() != 0 &&
      localWrites.size() == localWriteValues.size() && localFieldProjection != zc::none &&
      localReference == zc::none &&
      allNone(call, receiverCall, parameterReborrow, localBorrow, comparisonReturn,
              loops.loopBodyReturn, loops.comparisonLoopBodyReturn, unsafeBlockSpan)) {
    const bool initializedByAggregate = ZC_ASSERT_NONNULL(local).initializer != zc::none &&
                                        aggregate != zc::none && literal == zc::none &&
                                        parameterReference == zc::none;
    const bool uninitializedLocal = ZC_ASSERT_NONNULL(local).initializer == zc::none &&
                                    aggregate == zc::none && literal == zc::none &&
                                    parameterReference == zc::none;
    bool writesAreLiteralFields = initializedByAggregate || uninitializedLocal;
    if (writesAreLiteralFields) {
      for (size_t index = 0; index < localWrites.size(); ++index) {
        const auto& write = localWrites[index];
        const auto& writeValue = localWriteValues[index];
        if (write.field == zc::none || writeValue.literal == zc::none ||
            writeValue.parameter != zc::none || writeValue.binary != zc::none) {
          writesAreLiteralFields = false;
          break;
        }
      }
    }
    if (writesAreLiteralFields) {
      return PendingFunctionShape(LocalFieldProjectionReturn{
          zc::mv(ZC_ASSERT_NONNULL(local)), zc::mv(aggregate), zc::mv(localWrites),
          zc::mv(localWriteValues), zc::mv(ZC_ASSERT_NONNULL(localFieldProjection))});
    }
  }
  // Direct call family.
  if (call != zc::none && literal != zc::none && local != zc::none &&
      ZC_ASSERT_NONNULL(local).initializer != zc::none && localReference == zc::none &&
      aggregate == zc::none && allNone(receiverCall, receiverSelfCall, parameterReference) &&
      callFieldsClear) {
    return PendingFunctionShape(DirectScalarLocalCallReturn{zc::mv(ZC_ASSERT_NONNULL(call)),
                                                            zc::mv(ZC_ASSERT_NONNULL(literal)),
                                                            zc::mv(ZC_ASSERT_NONNULL(local))});
  }
  if (call != zc::none && aggregate != zc::none && local != zc::none &&
      ZC_ASSERT_NONNULL(local).initializer != zc::none && localReference == zc::none &&
      receiverCall == zc::none && receiverSelfCall == zc::none && literal == zc::none &&
      parameterReference == zc::none && callFieldsClear) {
    return PendingFunctionShape(DirectAggregateCallReturn{zc::mv(ZC_ASSERT_NONNULL(call)),
                                                          zc::mv(ZC_ASSERT_NONNULL(aggregate)),
                                                          zc::mv(ZC_ASSERT_NONNULL(local))});
  }
  if (call != zc::none && initializerCall != zc::none && local != zc::none &&
      ZC_ASSERT_NONNULL(local).initializer != zc::none && localReference == zc::none &&
      aggregate == zc::none &&
      allNone(receiverCall, receiverSelfCall, literal, parameterReference) && callFieldsClear) {
    return PendingFunctionShape(DirectExistentialCallReturn{
        zc::mv(ZC_ASSERT_NONNULL(call)), zc::mv(ZC_ASSERT_NONNULL(initializerCall)),
        zc::mv(ZC_ASSERT_NONNULL(local))});
  }
  if (call != zc::none && local == zc::none &&
      allNone(receiverCall, aggregate, localReference, literal, parameterReference) &&
      callFieldsClear) {
    if (shape.returnsErrorPropagateCall) {
      return PendingFunctionShape(ErrorPropagateCallReturn{zc::mv(ZC_ASSERT_NONNULL(call))});
    }
    if (shape.returnsErrorUnwrapCall) {
      return PendingFunctionShape(
          ErrorUnwrapCallReturn{zc::mv(ZC_ASSERT_NONNULL(call)), zc::none, zc::none});
    }
    return PendingFunctionShape(DirectCallReturn{zc::mv(ZC_ASSERT_NONNULL(call))});
  }
  if (call != zc::none && local != zc::none && ZC_ASSERT_NONNULL(local).initializer != zc::none &&
      localReference != zc::none && allNone(receiverCall, aggregate, literal, parameterReference) &&
      callFieldsClear) {
    return PendingFunctionShape(DirectCallInitializerReturn{
        zc::mv(ZC_ASSERT_NONNULL(call)), zc::mv(ZC_ASSERT_NONNULL(local)),
        zc::mv(ZC_ASSERT_NONNULL(localReference))});
  }
  // Discarded receiver call + trailing receiver call return.
  if (statementReceiverCall != zc::none && statementReceiverReference != zc::none &&
      receiverCall != zc::none && local != zc::none &&
      ZC_ASSERT_NONNULL(local).initializer != zc::none && aggregate != zc::none &&
      localReference != zc::none &&
      allNone(call, literal, parameterReference, parameterFieldWrite) &&
      allEmpty(localWrites, localWriteValues) &&
      allNone(localFieldProjection, parameterReborrow, localBorrow, comparisonReturn,
              loops.loopBodyReturn, loops.comparisonLoopBodyReturn, unsafeBlockSpan)) {
    return PendingFunctionShape(DiscardedReceiverCall{
        zc::mv(ZC_ASSERT_NONNULL(statementReceiverCall)),
        zc::mv(ZC_ASSERT_NONNULL(statementReceiverReference)),
        zc::mv(ZC_ASSERT_NONNULL(receiverCall)), zc::mv(ZC_ASSERT_NONNULL(local)),
        zc::mv(ZC_ASSERT_NONNULL(aggregate)), zc::mv(ZC_ASSERT_NONNULL(localReference))});
  }
  // Receiver call return.
  const bool initializedReceiver = parameterReference == zc::none
                                       ? (aggregate != zc::none) != (literal != zc::none)
                                       : aggregate == zc::none && literal == zc::none &&
                                             local != zc::none &&
                                             ZC_ASSERT_NONNULL(local).erasure != zc::none;
  if (receiverCall != zc::none && local != zc::none &&
      ZC_ASSERT_NONNULL(local).initializer != zc::none && localReference != zc::none &&
      initializedReceiver && allNone(call, statementReceiverCall, statementReceiverReference) &&
      callFieldsClear) {
    return PendingFunctionShape(
        ReceiverCallReturn{zc::mv(ZC_ASSERT_NONNULL(receiverCall)),
                           zc::mv(ZC_ASSERT_NONNULL(local)), zc::mv(aggregate), zc::mv(literal),
                           zc::mv(parameterReference), zc::mv(ZC_ASSERT_NONNULL(localReference))});
  }
  // Receiver self call return.
  if (receiverSelfCall != zc::none && methodReceiver != zc::none &&
      allNone(local, localReference, aggregate, call, receiverCall, literal, parameterReference,
              parameterFieldProjection, parameterFieldWrite, parameterFieldWriteLiteral) &&
      callFieldsClear) {
    return PendingFunctionShape(
        ReceiverSelfCallReturn{zc::mv(ZC_ASSERT_NONNULL(receiverSelfCall))});
  }
  // Parameter receiver call return.
  if (receiverCall != zc::none && receiverCallParameterKey != zc::none &&
      receiverCallParameterSpan != zc::none &&
      ZC_ASSERT_NONNULL(receiverCall).interface != zc::none &&
      allNone(local, localReference, aggregate, literal, call, methodReceiver, receiverSelfCall,
              parameterReference) &&
      callFieldsClear) {
    return PendingFunctionShape(
        ParameterReceiverCallReturn{zc::mv(ZC_ASSERT_NONNULL(receiverCall)),
                                    zc::mv(ZC_ASSERT_NONNULL(receiverCallParameterKey)),
                                    zc::mv(ZC_ASSERT_NONNULL(receiverCallParameterSpan))});
  }
  // Loop body return.
  if (loops.loopBodyReturn != zc::none && local != zc::none &&
      ZC_ASSERT_NONNULL(local).initializer != zc::none && localWrites.size() != 0 &&
      localWrites.size() == localWriteValues.size() && localReference != zc::none &&
      allNone(call, receiverCall, aggregate, localFieldProjection, parameterReborrow, localBorrow,
              comparisonReturn, loops.comparisonLoopBodyReturn, unsafeBlockSpan)) {
    bool loopWritesArePlain = true;
    for (const auto& write : localWrites) {
      if (write.field != zc::none) loopWritesArePlain = false;
    }
    const bool loopInitializedByLeaf = (literal != zc::none) != (parameterReference != zc::none);
    if (loopWritesArePlain && loopInitializedByLeaf) {
      return PendingFunctionShape(LoopBodyReturn{
          zc::mv(ZC_ASSERT_NONNULL(loops.loopBodyReturn)), zc::mv(ZC_ASSERT_NONNULL(local)),
          zc::mv(literal), zc::mv(parameterReference), zc::mv(localWrites),
          zc::mv(localWriteValues), zc::mv(ZC_ASSERT_NONNULL(localReference))});
    }
  }
  // Comparison loop body return.
  if (loops.comparisonLoopBodyReturn != zc::none && local != zc::none &&
      ZC_ASSERT_NONNULL(local).initializer != zc::none && localWrites.size() != 0 &&
      localWrites.size() == localWriteValues.size() && localReference != zc::none &&
      allNone(call, receiverCall, aggregate, localFieldProjection, parameterReborrow, localBorrow,
              comparisonReturn, loops.loopBodyReturn, unsafeBlockSpan)) {
    bool loopWritesArePlain = true;
    for (const auto& write : localWrites) {
      if (write.field != zc::none) loopWritesArePlain = false;
    }
    const bool loopInitializedByLeaf = (literal != zc::none) != (parameterReference != zc::none);
    if (loopWritesArePlain && loopInitializedByLeaf) {
      return PendingFunctionShape(ComparisonLoopBodyReturn{
          zc::mv(ZC_ASSERT_NONNULL(loops.comparisonLoopBodyReturn)),
          zc::mv(ZC_ASSERT_NONNULL(local)), zc::mv(literal), zc::mv(parameterReference),
          zc::mv(localWrites), zc::mv(localWriteValues),
          zc::mv(ZC_ASSERT_NONNULL(localReference))});
    }
  }
  // For-loop return.
  if (loops.forLoopReturn != zc::none &&
      allNone(local, call, receiverCall, aggregate, localReference, localFieldProjection,
              parameterFieldProjection, parameterReference, parameterReborrow, localBorrow,
              comparisonReturn, loops.loopBodyReturn, loops.comparisonLoopBodyReturn,
              unsafeBlockSpan) &&
      allEmpty(localWrites, localWriteValues)) {
    return PendingFunctionShape(ForLoopReturn{zc::mv(ZC_ASSERT_NONNULL(loops.forLoopReturn)),
                                              zc::mv(ZC_ASSERT_NONNULL(literal))});
  }
  // For-loop accumulator return.
  if (loops.forLoopAccumulatorReturn != zc::none &&
      allNone(local, call, receiverCall, aggregate, localReference, localFieldProjection,
              parameterFieldProjection, parameterReference, parameterReborrow, localBorrow,
              comparisonReturn, loops.loopBodyReturn, loops.comparisonLoopBodyReturn,
              loops.forLoopReturn, loops.forInLoopAccumulatorReturn, unsafeBlockSpan) &&
      allEmpty(localWrites, localWriteValues)) {
    return PendingFunctionShape(
        ForLoopAccumulatorReturn{zc::mv(ZC_ASSERT_NONNULL(loops.forLoopAccumulatorReturn))});
  }
  // Nested for-loop accumulator return.
  if (loops.nestedForLoopAccumulatorReturn != zc::none &&
      allNone(local, call, receiverCall, aggregate, localReference, localFieldProjection,
              parameterFieldProjection, parameterReference, parameterReborrow, localBorrow,
              comparisonReturn, loops.loopBodyReturn, loops.comparisonLoopBodyReturn,
              loops.forLoopReturn, loops.forLoopAccumulatorReturn, loops.forInLoopAccumulatorReturn,
              unsafeBlockSpan) &&
      allEmpty(localWrites, localWriteValues)) {
    return PendingFunctionShape(NestedForLoopAccumulatorReturn{
        zc::mv(ZC_ASSERT_NONNULL(loops.nestedForLoopAccumulatorReturn))});
  }
  // For-in loop accumulator return.
  if (loops.forInLoopAccumulatorReturn != zc::none &&
      allNone(local, call, receiverCall, aggregate, localReference, localFieldProjection,
              parameterFieldProjection, parameterReference, parameterReborrow, localBorrow,
              comparisonReturn, loops.loopBodyReturn, loops.comparisonLoopBodyReturn,
              loops.forLoopReturn, loops.forLoopAccumulatorReturn,
              loops.nestedForLoopAccumulatorReturn, unsafeBlockSpan) &&
      allEmpty(localWrites, localWriteValues)) {
    return PendingFunctionShape(
        ForInLoopAccumulatorReturn{zc::mv(ZC_ASSERT_NONNULL(loops.forInLoopAccumulatorReturn))});
  }
  // Bare parameter reborrow return.
  if (parameterReborrow != zc::none && allNone(local, literal, parameterReference, localBorrow) &&
      borrowCarriersClear) {
    return PendingFunctionShape(
        ParameterReborrowReturn{zc::mv(ZC_ASSERT_NONNULL(parameterReborrow))});
  }
  // Unsafe-block-wrapped scalar literal return.
  if (literal != zc::none && unsafeBlockSpan != zc::none &&
      allNone(local, parameterReference, parameterReborrow, localBorrow) && borrowCarriersClear) {
    return PendingFunctionShape(UnsafeScalarReturn{zc::mv(ZC_ASSERT_NONNULL(literal))});
  }
  // Raw-pointer write-read return.
  if (rawDereferenceWrite != zc::none && rawDereferenceSource != zc::none &&
      unsafeBlockSpan != zc::none && writeUnsafeBlockSpan != zc::none &&
      rawDereferenceWriteLiteral != zc::none &&
      allNone(literal, local, parameterReference, parameterReborrow, localBorrow) &&
      borrowCarriersClear) {
    return PendingFunctionShape(
        RawPointerWriteReturn{zc::mv(ZC_ASSERT_NONNULL(rawDereferenceWrite)),
                              zc::mv(ZC_ASSERT_NONNULL(writeUnsafeBlockSpan)),
                              zc::mv(ZC_ASSERT_NONNULL(rawDereferenceWriteLiteral)),
                              zc::mv(ZC_ASSERT_NONNULL(rawDereferenceSource))});
  }
  // Raw-pointer dereference return.
  if (rawDereferenceSource != zc::none && unsafeBlockSpan != zc::none &&
      allNone(literal, local, parameterReference, parameterReborrow, localBorrow) &&
      borrowCarriersClear) {
    return PendingFunctionShape(
        RawDereferenceReturn{zc::mv(ZC_ASSERT_NONNULL(rawDereferenceSource))});
  }
  // Local-alias reborrow return.
  if (local != zc::none && ZC_ASSERT_NONNULL(local).initializer != zc::none &&
      parameterReference != zc::none && parameterReborrow != zc::none && literal == zc::none &&
      localBorrow == zc::none && borrowCarriersClear) {
    return PendingFunctionShape(LocalAliasReborrowReturn{
        zc::mv(ZC_ASSERT_NONNULL(local)), zc::mv(ZC_ASSERT_NONNULL(parameterReference)),
        zc::mv(ZC_ASSERT_NONNULL(parameterReborrow))});
  }
  // Local borrow return.
  if (local != zc::none && ZC_ASSERT_NONNULL(local).initializer != zc::none &&
      localBorrow != zc::none && parameterReborrow == zc::none &&
      allNone(call, receiverCall, aggregate, localReference, localFieldProjection, comparisonReturn,
              loops.loopBodyReturn, loops.comparisonLoopBodyReturn) &&
      allEmpty(localWrites, localWriteValues) &&
      ((literal != zc::none) != (parameterReference != zc::none))) {
    return PendingFunctionShape(LocalBorrowReturn{zc::mv(ZC_ASSERT_NONNULL(local)), zc::mv(literal),
                                                  zc::mv(parameterReference),
                                                  zc::mv(ZC_ASSERT_NONNULL(localBorrow))});
  }
  // Uninitialized local reference return. The binding has no initializer;
  // the ownership checker rejects the read (ZOM4093), but HIR must still
  // construct the binding for the checker to validate.
  if (local != zc::none && ZC_ASSERT_NONNULL(local).initializer == zc::none &&
      localReference != zc::none &&
      allNone(literal, call, receiverCall, aggregate, localFieldProjection, parameterReference,
              parameterReborrow, localBorrow, comparisonReturn, loops.loopBodyReturn,
              loops.comparisonLoopBodyReturn, unsafeBlockSpan) &&
      allEmpty(localWrites, localWriteValues)) {
    return PendingFunctionShape(UninitializedLocalReturn{
        zc::mv(ZC_ASSERT_NONNULL(local)), zc::mv(ZC_ASSERT_NONNULL(localReference))});
  }
  // Uninitialized local field projection return. Mirrors the
  // uninitialized local reference return for field projections.
  if (local != zc::none && ZC_ASSERT_NONNULL(local).initializer == zc::none &&
      localFieldProjection != zc::none &&
      allNone(literal, call, receiverCall, aggregate, localReference, parameterReference,
              parameterReborrow, localBorrow, comparisonReturn, loops.loopBodyReturn,
              loops.comparisonLoopBodyReturn, unsafeBlockSpan) &&
      allEmpty(localWrites, localWriteValues)) {
    return PendingFunctionShape(UninitializedFieldProjectionReturn{
        zc::mv(ZC_ASSERT_NONNULL(local)), zc::mv(ZC_ASSERT_NONNULL(localFieldProjection))});
  }
  // Catch-all: generic materializer shape.
  return PendingFunctionShape(
      GenericShape{zc::mv(literal), zc::mv(local), zc::mv(aggregate), zc::mv(localWrites),
                   zc::mv(localWriteValues), zc::mv(localReference), zc::mv(localFieldProjection),
                   zc::mv(parameterReference), zc::mv(parameterReborrow), zc::mv(localBorrow),
                   zc::mv(comparisonReturn), shape.returnsErrorUnwrapCall});
}

}  // namespace zomlang::compiler::hir::detail
