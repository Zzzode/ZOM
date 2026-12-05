// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

// Each entry gives the node kind, payload type and slice accessor.
ZOM_HIR_NODE(ValueDeclaration, HirValueDeclaration, declarations)
ZOM_HIR_NODE(Function, HirFunctionDeclaration, functions)
ZOM_HIR_NODE(Block, HirBlockStatement, blocks)
ZOM_HIR_NODE(Return, HirReturnStatement, returns)
ZOM_HIR_NODE(BindingPattern, HirBindingPattern, patterns)
ZOM_HIR_NODE(ScalarLiteral, HirScalarLiteralExpression, expressions)
ZOM_HIR_NODE(Aggregate, HirNominalAggregateExpression, aggregates)
ZOM_HIR_NODE(LocalBinding, HirLocalBinding, locals)
ZOM_HIR_NODE(LocalWrite, HirLocalWriteStatement, localWrites)
ZOM_HIR_NODE(LocalReference, HirLocalReferenceExpression, localReferences)
ZOM_HIR_NODE(LocalFieldProjection, HirLocalFieldProjectionExpression, localFieldProjections)
ZOM_HIR_NODE(ParameterFieldProjection, HirParameterFieldProjectionExpression,
             parameterFieldProjections)
ZOM_HIR_NODE(ParameterFieldWrite, HirParameterFieldWriteStatement, parameterFieldWrites)
ZOM_HIR_NODE(RawPointerWrite, HirRawPointerWriteStatement, rawPointerWrites)
ZOM_HIR_NODE(ParameterReference, HirParameterReferenceExpression, parameterReferences)
ZOM_HIR_NODE(ParameterReborrow, HirParameterReborrowExpression, parameterReborrows)
ZOM_HIR_NODE(LocalBorrow, HirLocalBorrowExpression, localBorrows)
ZOM_HIR_NODE(DirectCall, HirDirectCallExpression, calls)
ZOM_HIR_NODE(ClosureAddress, HirClosureAddressExpression, closureAddresses)
ZOM_HIR_NODE(IndirectCall, HirIndirectCallExpression, indirectCalls)
ZOM_HIR_NODE(ReceiverCall, HirReceiverCallExpression, receiverCalls)
ZOM_HIR_NODE(TaskSpawn, HirTaskSpawnExpression, taskSpawns)
ZOM_HIR_NODE(TaskJoin, HirTaskJoinExpression, taskJoins)
ZOM_HIR_NODE(UnsafeBlock, HirUnsafeBlockExpression, unsafeBlocks)
ZOM_HIR_NODE(PrimitiveBinary, HirPrimitiveBinaryExpression, primitiveBinaryOperations)
ZOM_HIR_NODE(Conditional, HirConditionalExpression, conditionals)
ZOM_HIR_NODE(Loop, HirLoopStatement, loops)
ZOM_HIR_NODE(ConditionalLocalWrite, HirConditionalLocalWriteStatement, conditionalLocalWrites)
ZOM_HIR_NODE(ScopeExpression, HirScopeExpression, scopeExpressions)
ZOM_HIR_NODE(ScopeStatement, HirScopeStatement, scopeStatements)
ZOM_HIR_NODE(LocalIndexProjection, HirLocalIndexExpression, localIndexProjections)
