// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/hir/hir-dump.h"

#include "compiler/checker/admission/surface-admission.h"
#include "zc/core/encoding.h"

namespace zomlang::compiler::hir::detail {

zc::Maybe<zc::String> dumpHirNodes(const VerifiedHirModule& hir,
                                   const checker::CheckerIdentityAuthority& identities,
                                   const type::SemanticTypeStore& types,
                                   zc::Vector<char>&& output) {
  const auto module = hir.module();
  for (const auto& pattern : hir.patterns()) {
    append(output, "pattern h"_zc);
    append(output, zc::str(pattern.node.ordinal()));
    append(output, " binding="_zc);
    auto definition = identities.definition(pattern.binding);
    if (definition == zc::none) return zc::none;
    ZC_IF_SOME(key, definition) { append(output, zc::encodeHex(key.key().encode().asPtr())); }
    append(output, "\n"_zc);
  }
  const auto appendErasure = [&](const zc::Maybe<HirErasureRecord>& adjustment) {
    ZC_IF_SOME(erasure, adjustment) {
      const auto source = types.get(erasure.sourceType);
      const auto target = types.get(erasure.targetType);
      if (!source.is<type::SemanticTypeLookup>() || !target.is<type::SemanticTypeLookup>())
        return false;
      append(output, " erase-from="_zc);
      append(output, zc::encodeHex(source.get<type::SemanticTypeLookup>().key().bytes()));
      append(output, " erase-to="_zc);
      append(output, zc::encodeHex(target.get<type::SemanticTypeLookup>().key().bytes()));
    }
    return true;
  };
  for (const auto& function : hir.functions()) {
    auto definition = identities.definition(function.definition);
    auto resultType = types.get(function.resultType);
    if (definition == zc::none || !resultType.is<type::SemanticTypeLookup>()) return zc::none;
    append(output, "function h"_zc);
    append(output, zc::str(function.node.ordinal()));
    append(output, " def="_zc);
    ZC_IF_SOME(key, definition) { append(output, zc::encodeHex(key.key().encode().asPtr())); }
    append(output, " result="_zc);
    append(output, zc::encodeHex(resultType.get<type::SemanticTypeLookup>().key().bytes()));
    append(output, " body=h"_zc);
    append(output, zc::str(function.body.ordinal()));
    if (!appendErasure(function.returnErasure)) return zc::none;
    append(output, "\n"_zc);
  }
  for (const auto& block : hir.blocks()) {
    append(output, "block h"_zc);
    append(output, zc::str(block.node.ordinal()));
    for (const auto statement : block.statements) {
      append(output, " statement=h"_zc);
      append(output, zc::str(statement.ordinal()));
    }
    append(output, "\n"_zc);
  }
  const auto appendScope = [&](zc::StringPtr kind, const auto& scope) {
    append(output, kind);
    append(output, zc::str(scope.node.ordinal()));
    for (const auto statement : scope.statements) {
      append(output, " statement=h"_zc);
      append(output, zc::str(statement.ordinal()));
    }
  };
  for (const auto& scope : hir.scopeStatements()) {
    appendScope("scope-statement h"_zc, scope);
    append(output, "\n"_zc);
  }
  for (const auto& scope : hir.scopeExpressions()) {
    appendScope("scope-expression h"_zc, scope);
    append(output, " value=h"_zc);
    append(output, zc::str(scope.value.ordinal()));
    append(output, "\n"_zc);
  }
  for (const auto& statement : hir.returns()) {
    append(output, "return h"_zc);
    append(output, zc::str(statement.node.ordinal()));
    if (statement.value.isValid()) {
      append(output, " value=h"_zc);
      append(output, zc::str(statement.value.ordinal()));
    } else {
      append(output, " value=unit"_zc);
    }
    append(output, "\n"_zc);
  }
  for (const auto& aggregate : hir.aggregates()) {
    if (aggregate.evaluatedElements.empty()) continue;
    append(output, zc::str("aggregate h", aggregate.node.ordinal()));
    for (const auto& element : aggregate.evaluatedElements) {
      const auto field = identities.definition(element.field);
      if (field == zc::none) return zc::none;
      append(output, " field="_zc);
      append(output, zc::encodeHex(ZC_ASSERT_NONNULL(field).key().encode().asPtr()));
      append(output, zc::str(" value=h", element.expression.ordinal()));
    }
    append(output, "\n"_zc);
  }
  for (const auto& expression : hir.expressions()) {
    append(output, "literal h"_zc);
    append(output, zc::str(expression.node.ordinal()));
    append(output, " value="_zc);
    auto encoded =
        checker::signature::SignatureFactsCanonicalCodec::encodeCanonicalConstValueFromAuthority(
            expression.value, module, identities, types);
    if (encoded == zc::none) return zc::none;
    ZC_IF_SOME(bytes, encoded) { append(output, zc::encodeHex(bytes.asPtr())); }
    append(output, "\n"_zc);
  }
  for (const auto& local : hir.locals()) {
    auto semanticType = types.get(local.type);
    if (!semanticType.is<type::SemanticTypeLookup>()) return zc::none;
    append(output, "local h"_zc);
    append(output, zc::str(local.node.ordinal()));
    append(output, " l"_zc);
    append(output, zc::str(local.local.ordinal()));
    append(output, " type="_zc);
    append(output, zc::encodeHex(semanticType.get<type::SemanticTypeLookup>().key().bytes()));
    append(output, " initializer="_zc);
    ZC_IF_SOME(initializer, local.initializer) {
      append(output, "h"_zc);
      append(output, zc::str(initializer.ordinal()));
    } else {
      append(output, "none"_zc);
    }
    append(output, "\n"_zc);
  }
  for (const auto& reference : hir.localReferences()) {
    auto semanticType = types.get(reference.type);
    if (!semanticType.is<type::SemanticTypeLookup>()) return zc::none;
    append(output, "local-ref h"_zc);
    append(output, zc::str(reference.node.ordinal()));
    append(output, " l"_zc);
    append(output, zc::str(reference.local.ordinal()));
    append(output, " type="_zc);
    append(output, zc::encodeHex(semanticType.get<type::SemanticTypeLookup>().key().bytes()));
    append(output, "\n"_zc);
  }
  for (const auto& reference : hir.localIndexProjections()) {
    auto semanticType = types.get(reference.type);
    if (!semanticType.is<type::SemanticTypeLookup>()) return zc::none;
    append(output, "local-index h"_zc);
    append(output, zc::str(reference.node.ordinal()));
    append(output, " l"_zc);
    append(output, zc::str(reference.local.ordinal()));
    append(output, " index=h"_zc);
    append(output, zc::str(reference.index.ordinal()));
    append(output, " type="_zc);
    append(output, zc::encodeHex(semanticType.get<type::SemanticTypeLookup>().key().bytes()));
    append(output, "\n"_zc);
  }
  for (const auto& write : hir.localWrites()) {
    auto semanticType = types.get(write.type);
    if (!semanticType.is<type::SemanticTypeLookup>()) return zc::none;
    append(output, "local-write h"_zc);
    append(output, zc::str(write.node.ordinal()));
    append(output, " l"_zc);
    append(output, zc::str(write.local.ordinal()));
    append(output, " value=h"_zc);
    append(output, zc::str(write.value.ordinal()));
    append(output, " kind="_zc);
    append(output, write.kind == HirLocalWriteKind::Initialize ? "initialize"_zc : "overwrite"_zc);
    // A field write (`cell.a = 7`) carries the projected field definition; a
    // whole-local write leaves it empty. Print the field key so the dump shows
    // which projection the write initializes or overwrites.
    ZC_IF_SOME(fieldDef, write.field) {
      auto fieldDefinition = identities.definition(fieldDef);
      if (fieldDefinition == zc::none) return zc::none;
      append(output, " field="_zc);
      append(output, zc::encodeHex(ZC_ASSERT_NONNULL(fieldDefinition).key().encode().asPtr()));
    }
    if (write.index.isValid()) {
      append(output, " index=h"_zc);
      append(output, zc::str(write.index.ordinal()));
    }
    if (!appendErasure(write.erasure)) return zc::none;
    append(output, "\n"_zc);
  }
  for (const auto& call : hir.calls()) {
    auto callee = identities.definition(call.callee);
    auto calleeType = types.get(call.calleeType);
    auto resultType = types.get(call.resultType);
    if (callee == zc::none || !calleeType.is<type::SemanticTypeLookup>() ||
        !resultType.is<type::SemanticTypeLookup>()) {
      return zc::none;
    }
    if (call.linkage == HirLinkage::ExternalCdecl) {
      append(output, zc::str("extern-cdecl ", ZC_ASSERT_NONNULL(callee).record().name(), " "));
    }
    append(output, "call h"_zc);
    append(output, zc::str(call.node.ordinal()));
    append(output, " callee="_zc);
    ZC_IF_SOME(key, callee) { append(output, zc::encodeHex(key.key().encode().asPtr())); }
    append(output, " callee-type="_zc);
    append(output, zc::encodeHex(calleeType.get<type::SemanticTypeLookup>().key().bytes()));
    append(output, " result="_zc);
    append(output, zc::encodeHex(resultType.get<type::SemanticTypeLookup>().key().bytes()));
    append(output, " nargs="_zc);
    append(output, zc::str(call.arguments.size()));
    // Generic monomorphization evidence is rendered as a presence marker so the
    // dump text stays independent of per-session handle brands and build order.
    ZC_IF_SOME(substitution, call.substitution) {
      (void)substitution;
      append(output, " generic="_zc);
    }
    ZC_IF_SOME(witnesses, call.witnesses) {
      (void)witnesses;
      append(output, " witnessed="_zc);
    }
    for (size_t index = 0; index < call.arguments.size(); ++index) {
      const auto& argument = call.arguments[index];
      auto argumentType = types.get(argument.type);
      if (!argumentType.is<type::SemanticTypeLookup>()) return zc::none;
      append(output, " arg"_zc);
      append(output, zc::str(index));
      append(output, "-type="_zc);
      append(output, zc::encodeHex(argumentType.get<type::SemanticTypeLookup>().key().bytes()));
      // An argument is a constant or a parameter reference; encode a discriminating
      // tag so the two shapes never collide in the canonical text.
      ZC_IF_SOME(value, argument.value) {
        append(output, " arg"_zc);
        append(output, zc::str(index));
        append(output, "-const="_zc);
        auto encoded = checker::signature::SignatureFactsCanonicalCodec::
            encodeCanonicalConstValueFromAuthority(value, module, identities, types);
        if (encoded == zc::none) return zc::none;
        ZC_IF_SOME(bytes, encoded) { append(output, zc::encodeHex(bytes.asPtr())); }
      }
      ZC_IF_SOME(parameter, argument.parameter) {
        append(output, " arg"_zc);
        append(output, zc::str(index));
        append(output, "-param="_zc);
        append(output, zc::encodeHex(parameter.encode().asPtr()));
      }
      ZC_IF_SOME(expression, argument.expression) {
        append(output, zc::str(" arg", index, "-expr=h", expression.ordinal()));
      }
    }
    append(output, "\n"_zc);
  }
  for (const auto& spawn : hir.taskSpawns()) {
    auto callee = identities.definition(spawn.callee);
    auto entry = identities.definition(spawn.entryCallee);
    auto resultType = types.get(spawn.resultType);
    if (callee == zc::none || entry == zc::none || !resultType.is<type::SemanticTypeLookup>()) {
      return zc::none;
    }
    append(output, "task-spawn h"_zc);
    append(output, zc::str(spawn.node.ordinal()));
    append(output, " callee="_zc);
    append(output, zc::encodeHex(ZC_ASSERT_NONNULL(callee).key().encode().asPtr()));
    append(output, " entry="_zc);
    append(output, zc::encodeHex(ZC_ASSERT_NONNULL(entry).key().encode().asPtr()));
    append(output, " arg=h"_zc);
    append(output, zc::str(spawn.argument.ordinal()));
    append(output, " result="_zc);
    append(output, zc::encodeHex(resultType.get<type::SemanticTypeLookup>().key().bytes()));
    append(output, "\n"_zc);
  }
  for (const auto& join : hir.taskJoins()) {
    auto callee = identities.definition(join.callee);
    auto resultType = types.get(join.resultType);
    if (callee == zc::none || !resultType.is<type::SemanticTypeLookup>()) { return zc::none; }
    append(output, "task-join h"_zc);
    append(output, zc::str(join.node.ordinal()));
    append(output, " callee="_zc);
    append(output, zc::encodeHex(ZC_ASSERT_NONNULL(callee).key().encode().asPtr()));
    append(output, " handle=h"_zc);
    append(output, zc::str(join.handle.ordinal()));
    append(output, " result="_zc);
    append(output, zc::encodeHex(resultType.get<type::SemanticTypeLookup>().key().bytes()));
    append(output, "\n"_zc);
  }
  for (const auto& unsafeBlock : hir.unsafeBlocks()) {
    auto resultType = types.get(unsafeBlock.type);
    if (!resultType.is<type::SemanticTypeLookup>()) return zc::none;
    appendScope("unsafe-block h"_zc, unsafeBlock);
    if (unsafeBlock.body.isValid()) {
      append(output, zc::str(" body=h", unsafeBlock.body.ordinal()));
    } else {
      append(output, " body=unit"_zc);
    }
    append(output, " type="_zc);
    append(output, zc::encodeHex(resultType.get<type::SemanticTypeLookup>().key().bytes()));
    append(output, "\n"_zc);
  }
  for (const auto& unsafeStatement : hir.unsafeStatements()) {
    appendScope("unsafe-statement h"_zc, unsafeStatement);
    append(output, "\n"_zc);
  }
  const auto appendType = [&](zc::StringPtr label, identity::SemanticTypeId id) {
    auto lookup = types.get(id);
    if (!lookup.is<type::SemanticTypeLookup>()) return false;
    append(output, label);
    append(output, zc::encodeHex(lookup.get<type::SemanticTypeLookup>().key().bytes()));
    return true;
  };
  const auto appendField = [&](identity::DefId id) {
    ZC_IF_SOME(field, identities.definition(id)) {
      append(output, " field="_zc);
      append(output, zc::encodeHex(field.key().encode().asPtr()));
      return true;
    }
    return false;
  };
  for (const auto& borrow : hir.borrows()) {
    append(output, zc::str("borrow h", borrow.node.ordinal(), " place=h", borrow.place.ordinal()));
    append(output,
           borrow.mutability == type::semantic::Mutability::Mutable ? " mut"_zc : " shared"_zc);
    if (!appendType(" source="_zc, borrow.sourceType) || !appendType(" type="_zc, borrow.type))
      return zc::none;
    append(output, "\n"_zc);
  }
  for (const auto& cast : hir.pointerCasts()) {
    using checker::checked::CastKind;
    append(output,
           zc::str("pointer-cast h", cast.node.ordinal(), " operand=h", cast.operand.ordinal()));
    switch (cast.kind) {
      case CastKind::ReferenceToRawConst:
        append(output, " reference-to-raw-const"_zc);
        break;
      case CastKind::ReferenceToRawMutable:
        append(output, " reference-to-raw-mutable"_zc);
        break;
      case CastKind::RawMutToConst:
        append(output, " raw-mut-to-const"_zc);
        break;
      case CastKind::RawPointerReinterpret:
        append(output, " raw-pointer-reinterpret"_zc);
        break;
      default:
        return zc::none;
    }
    if (!appendType(" source="_zc, cast.sourceType) || !appendType(" type="_zc, cast.type))
      return zc::none;
    append(output, "\n"_zc);
  }
  for (const auto& read : hir.dereferences()) {
    append(output,
           zc::str("dereference h", read.node.ordinal(), " operand=h", read.operand.ordinal()));
    if (read.isRawPointer) append(output, " raw"_zc);
    if (!appendType(" source="_zc, read.sourceType) || !appendType(" type="_zc, read.type))
      return zc::none;
    append(output, "\n"_zc);
  }
  for (const auto& write : hir.dereferenceWrites()) {
    append(output, zc::str("dereference-write h", write.node.ordinal(), " target=h",
                           write.target.ordinal(), " value=h", write.value.ordinal()));
    if (write.isRawPointer) append(output, " raw"_zc);
    ZC_IF_SOME(field, write.field) {
      if (!appendField(field)) return zc::none;
    }
    if (!appendType(" target-type="_zc, write.targetType) || !appendType(" type="_zc, write.type))
      return zc::none;
    append(output, "\n"_zc);
  }
  for (const auto& field : hir.fieldProjections()) {
    append(output, zc::str("field-projection h", field.node.ordinal(), " object=h",
                           field.object.ordinal()));
    if (!appendField(field.field) || !appendType(" receiver="_zc, field.receiverType) ||
        !appendType(" type="_zc, field.type))
      return zc::none;
    append(output, "\n"_zc);
  }
  for (const auto& index : hir.indexProjections()) {
    append(output, zc::str("index-projection h", index.node.ordinal(), " object=h",
                           index.object.ordinal(), " index=h", index.index.ordinal()));
    if (!appendType(" array="_zc, index.arrayType) || !appendType(" type="_zc, index.type))
      return zc::none;
    append(output, "\n"_zc);
  }
  for (const auto& upcast : hir.dynUpcasts()) {
    const auto source = types.get(upcast.sourceType);
    const auto target = types.get(upcast.type);
    if (!source.is<type::SemanticTypeLookup>() || !target.is<type::SemanticTypeLookup>()) {
      return zc::none;
    }
    append(output, zc::str("dyn-upcast h", upcast.node.ordinal(), " operand=h",
                           upcast.operand.ordinal(), " source="));
    append(output, zc::encodeHex(source.get<type::SemanticTypeLookup>().key().bytes()));
    append(output, " target="_zc);
    append(output, zc::encodeHex(target.get<type::SemanticTypeLookup>().key().bytes()));
    append(output, "\n"_zc);
  }
  for (const auto& equality : hir.primitiveBinaryOperations()) {
    auto resultType = types.get(equality.type);
    if (!resultType.is<type::SemanticTypeLookup>()) return zc::none;
    append(output, "equality h"_zc);
    append(output, zc::str(equality.node.ordinal()));
    append(output, " left=h"_zc);
    append(output, zc::str(equality.left.ordinal()));
    append(output, " right=h"_zc);
    append(output, zc::str(equality.right.ordinal()));
    append(output, " type="_zc);
    append(output, zc::encodeHex(resultType.get<type::SemanticTypeLookup>().key().bytes()));
    append(output, "\n"_zc);
  }
  for (const auto& conditional : hir.conditionals()) {
    auto resultType = types.get(conditional.type);
    if (!resultType.is<type::SemanticTypeLookup>()) return zc::none;
    append(output, "conditional h"_zc);
    append(output, zc::str(conditional.node.ordinal()));
    append(output, " condition=h"_zc);
    append(output, zc::str(conditional.condition.ordinal()));
    append(output, " then=h"_zc);
    append(output, zc::str(conditional.thenReturnValue.ordinal()));
    append(output, " else=h"_zc);
    append(output, zc::str(conditional.elseReturnValue.ordinal()));
    append(output, " type="_zc);
    append(output, zc::encodeHex(resultType.get<type::SemanticTypeLookup>().key().bytes()));
    append(output, "\n"_zc);
  }
  for (const auto& loop : hir.loops()) {
    auto resultType = types.get(loop.type);
    if (!resultType.is<type::SemanticTypeLookup>()) return zc::none;
    append(output, "loop h"_zc);
    append(output, zc::str(loop.node.ordinal()));
    if (loop.condition.isValid()) {
      append(output, " condition=h"_zc);
      append(output, zc::str(loop.condition.ordinal()));
    } else {
      append(output, " condition=always"_zc);
    }
    if (loop.update.isValid()) {
      append(output, " update=h"_zc);
      append(output, zc::str(loop.update.ordinal()));
    }
    append(output, " type="_zc);
    append(output, zc::encodeHex(resultType.get<type::SemanticTypeLookup>().key().bytes()));
    append(output, "\n"_zc);
  }
  for (const auto& statement : hir.ifStatements()) {
    append(output,
           zc::str("if-statement h", statement.node.ordinal(), " condition=h",
                   statement.condition.ordinal(), " then=h", statement.thenBlock.ordinal()));
    if (statement.elseBlock.isValid()) {
      append(output, zc::str(" else=h", statement.elseBlock.ordinal()));
    }
    append(output, "\n"_zc);
  }
  for (const auto& statement : hir.loopJumps()) {
    const auto kind = statement.kind == HirLoopJumpKind::Break ? "break" : "continue";
    append(output, zc::str("loop-jump h", statement.node.ordinal(), " kind=", kind,
                           " target-depth=", statement.targetDepth, "\n"));
  }
  for (const auto& conditionalWrite : hir.conditionalLocalWrites()) {
    auto resultType = types.get(conditionalWrite.type);
    if (!resultType.is<type::SemanticTypeLookup>()) return zc::none;
    append(output, "conditional-local-write h"_zc);
    append(output, zc::str(conditionalWrite.node.ordinal()));
    append(output, " condition=h"_zc);
    append(output, zc::str(conditionalWrite.condition.ordinal()));
    append(output, " then=h"_zc);
    append(output, zc::str(conditionalWrite.thenWrite.ordinal()));
    if (conditionalWrite.elseWrite.isValid()) {
      append(output, " else=h"_zc);
      append(output, zc::str(conditionalWrite.elseWrite.ordinal()));
    }
    append(output, " type="_zc);
    append(output, zc::encodeHex(resultType.get<type::SemanticTypeLookup>().key().bytes()));
    append(output, "\n"_zc);
  }
  for (const auto& tuple : hir.tupleAggregates()) {
    append(output, zc::str("tuple-aggregate h", tuple.node.ordinal()));
    if (!appendType(" type="_zc, tuple.type)) return zc::none;
    for (const auto element : tuple.elements) {
      append(output, zc::str(" element=h", element.ordinal()));
    }
    append(output, "\n"_zc);
  }
  for (const auto& projection : hir.tupleProjections()) {
    append(output, zc::str("tuple-projection h", projection.node.ordinal(), " object=h",
                           projection.object.ordinal(), " index=", projection.index));
    if (!appendType(" tuple="_zc, projection.tupleType) ||
        !appendType(" type="_zc, projection.type))
      return zc::none;
    append(output, "\n"_zc);
  }
  const auto appendDefinition = [&](zc::StringPtr label, identity::DefId definition) {
    const auto key = identities.definition(definition);
    if (key == zc::none) return false;
    append(output, label);
    append(output, zc::encodeHex(ZC_ASSERT_NONNULL(key).key().encode().asPtr()));
    return true;
  };
  for (const auto& construction : hir.enumConstructions()) {
    append(output, zc::str("enum-construction h", construction.node.ordinal()));
    if (!appendDefinition(" enum="_zc, construction.definition) ||
        !appendDefinition(" variant="_zc, construction.variant) ||
        !appendType(" type="_zc, construction.type) ||
        !appendType(" tag-type="_zc, construction.tagType)) {
      return zc::none;
    }
    const auto tag =
        checker::signature::SignatureFactsCanonicalCodec::encodeCanonicalConstValueFromAuthority(
            construction.tag, module, identities, types);
    if (tag == zc::none) return zc::none;
    append(output, " tag="_zc);
    append(output, zc::encodeHex(ZC_ASSERT_NONNULL(tag).asPtr()));
    for (const auto& element : construction.elements) {
      append(output, zc::str(" payload=h", element.expression.ordinal()));
    }
    append(output, "\n"_zc);
  }
  for (const auto& address : hir.functionAddresses()) {
    append(output, zc::str("function-address h", address.node.ordinal()));
    if (!appendDefinition(" def="_zc, address.function) ||
        !appendType(" fn-type="_zc, address.functionType))
      return zc::none;
    append(output, "\n"_zc);
  }
  for (const auto& call : hir.functionValueCalls()) {
    append(output, zc::str("function-value-call h", call.node.ordinal(), " function=h",
                           call.function.ordinal()));
    if (!appendType(" fn-type="_zc, call.functionType) ||
        !appendType(" result="_zc, call.resultType))
      return zc::none;
    for (const auto& argument : call.arguments) {
      append(output, zc::str(" argument=h", ZC_ASSERT_NONNULL(argument.expression).ordinal()));
    }
    append(output, "\n"_zc);
  }
  for (const auto& environment : hir.closureEnvironments()) {
    append(output, zc::str("closure-environment h", environment.node.ordinal()));
    if (!appendDefinition(" def="_zc, environment.closure) ||
        !appendType(" type="_zc, environment.type)) {
      return zc::none;
    }
    for (const auto& capture : environment.captures) {
      append(output, zc::str(" capture=h", capture.place.ordinal(), "/",
                             static_cast<unsigned>(capture.mode)));
    }
    append(output, "\n"_zc);
  }
  for (const auto& call : hir.closureCalls()) {
    append(output, zc::str("closure-call h", call.node.ordinal(), " environment=h",
                           call.environment.ordinal()));
    if (!appendDefinition(" def="_zc, call.closure) ||
        !appendType(" result="_zc, call.resultType)) {
      return zc::none;
    }
    for (const auto& argument : call.arguments) {
      append(output, zc::str(" argument=h", ZC_ASSERT_NONNULL(argument.expression).ordinal()));
    }
    if (call.consumesEnvironment) append(output, " consumes"_zc);
    append(output, "\n"_zc);
  }
  for (const auto& write : hir.placeWrites()) {
    append(output, zc::str("place-write h", write.node.ordinal(), " place=h", write.place.ordinal(),
                           " value=h", write.value.ordinal(), "\n"));
  }
  for (const auto& discard : hir.discards()) {
    append(output,
           zc::str("discard h", discard.node.ordinal(), " value=h", discard.value.ordinal(), "\n"));
  }
  for (const auto& operation : hir.errorOperators()) {
    const auto kind = operation.kind == checker::checked::ErrorOperatorKind::Propagate
                          ? "propagate"_zc
                          : "unwrap"_zc;
    append(output, zc::str("error-operator h", operation.node.ordinal(), " kind=", kind,
                           " operand=h", operation.operand.ordinal()));
    if (!appendType(" success="_zc, operation.type) ||
        !appendType(" residual="_zc, operation.residualType)) {
      return zc::none;
    }
    append(output, "\n"_zc);
  }
  for (const auto& construction : hir.errorUnionConstructions()) {
    append(output, zc::str("error-union-construction h", construction.node.ordinal(), " value=h",
                           construction.value.ordinal()));
    if (!appendType(" type="_zc, construction.type) ||
        !appendType(" success="_zc, construction.successType) ||
        !appendType(" residual="_zc, construction.residualType)) {
      return zc::none;
    }
    append(output, "\n"_zc);
  }
  for (const auto& reference : hir.globalReferences()) {
    append(output, zc::str("global-ref h", reference.node.ordinal()));
    if (!appendDefinition(" def="_zc, reference.definition) ||
        !appendType(" type="_zc, reference.type)) {
      return zc::none;
    }
    append(output, "\n"_zc);
  }
  if (!dumpHirMatchAndArrays(hir, identities, types, output)) return zc::none;
  return zc::str(output.releaseAsArray());
}

}  // namespace zomlang::compiler::hir::detail
