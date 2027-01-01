// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include <cstdint>

#include "compiler/ast/generated/node-payload.h"
#include "compiler/ast/generated/node-traverse.h"
#include "compiler/basic/sort.h"
#include "compiler/binder/metadata/definition-inventory.h"
#include "compiler/checker/body/body-checker-context.h"
#include "compiler/checker/body/marker-proof.h"
#include "compiler/checker/core/marker-authority.h"
#include "compiler/checker/facts/nominal-substitution.h"
#include "compiler/checker/facts/scalar-literal-facts.h"
#include "compiler/checker/inference/inference-recovery-context.h"
#include "compiler/checker/operator-kind.h"
#include "compiler/type/semantic-type-data.h"
#include "compiler/type/type-substitution.h"

namespace zomlang::compiler::checker::body::detail {

zc::Maybe<uint32_t> definitionPreorder(const CheckerBoundModuleView& boundModule,
                                       identity::DefId definition) {
  ast::NodeId declaration;
  bool foundDefinition = false;
  for (const auto& candidate : boundModule.definitions().definitions()) {
    if (candidate.definition != definition) continue;
    if (foundDefinition) return zc::none;
    declaration = candidate.node;
    foundDefinition = true;
  }
  if (!foundDefinition) return zc::none;
  uint32_t preorder = 0;
  zc::Maybe<uint32_t> result;
  ast::visitTreePreOrder(boundModule.tree(), boundModule.tree().root(),
                         [&](ast::NodeId node, const ast::Node&) {
                           if (node == declaration) result = preorder;
                           ++preorder;
                         });
  return result;
}

checked::CheckedFactsSourceRejected rejectTypeMismatch(const BodyProductionSite& site,
                                                       uint32_t ownerPreorder,
                                                       identity::SemanticTypeId expected,
                                                       identity::SemanticTypeId actual) {
  zc::Maybe<identity::SemanticIdentifier> noExpectedAlias;
  zc::Maybe<identity::SemanticIdentifier> noActualAlias;
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  arguments.add(
      checked::CheckerDisplayArgument(checked::TypeDisplayArg{expected, zc::mv(noExpectedAlias)}));
  arguments.add(
      checked::CheckerDisplayArgument(checked::TypeDisplayArg{actual, zc::mv(noActualAlias)}));
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::TypeCheckerTypeMismatch(), checked::CheckerDiagnosticStage::Body,
      site.node, site.key.sourceSpan.clone(), zc::mv(arguments), zc::mv(notes),
      checked::CheckerDiagnosticProducer::Inference,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::TypeMismatch, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

// ZOM4045: a condition position carries a non-bool type. The single display
// argument is the actual type, matching the checked-facts projector contract
// (Type).
checked::CheckedFactsSourceRejected rejectConditionMustBeBool(const BodyProductionSite& site,
                                                              uint32_t ownerPreorder,
                                                              identity::SemanticTypeId actualType) {
  zc::Maybe<identity::SemanticIdentifier> noActualAlias;
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  arguments.add(
      checked::CheckerDisplayArgument(checked::TypeDisplayArg{actualType, zc::mv(noActualAlias)}));
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::ConditionMustBeBool(), checked::CheckerDiagnosticStage::Body,
      site.node, site.key.sourceSpan.clone(), zc::mv(arguments), zc::mv(notes),
      checked::CheckerDiagnosticProducer::Condition,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::TypeMismatch, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

// ZOM4030: a dereference operation's source is neither a reference nor a raw
// pointer. The single display argument is the actual source type, matching the
// checked-facts projector contract (Type, Body, Dereference, InvalidOperation).
checked::CheckedFactsSourceRejected rejectDereferenceNonReference(
    const BodyProductionSite& site, uint32_t ownerPreorder, identity::SemanticTypeId sourceType) {
  zc::Maybe<identity::SemanticIdentifier> noSourceAlias;
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  arguments.add(
      checked::CheckerDisplayArgument(checked::TypeDisplayArg{sourceType, zc::mv(noSourceAlias)}));
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::CannotDereferenceType(), checked::CheckerDiagnosticStage::Body,
      site.node, site.key.sourceSpan.clone(), zc::mv(arguments), zc::mv(notes),
      checked::CheckerDiagnosticProducer::Dereference,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::InvalidOperation, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

namespace {

zc::Vector<checked::CheckerDisplayArgument> castArguments(identity::SemanticTypeId source,
                                                          identity::SemanticTypeId target) {
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  arguments.add(checked::CheckerDisplayArgument(checked::TypeDisplayArg{source, zc::none}));
  arguments.add(checked::CheckerDisplayArgument(checked::TypeDisplayArg{target, zc::none}));
  return arguments;
}

}  // namespace

checked::CheckedFactsSourceRejected rejectInvalidCast(const BodyProductionSite& site,
                                                      uint32_t ownerPreorder,
                                                      identity::SemanticTypeId sourceType,
                                                      identity::SemanticTypeId targetType) {
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::CheckerInvalidCast(),
      checked::CheckerDiagnosticStage::Body,
      site.node,
      site.key.sourceSpan.clone(),
      castArguments(sourceType, targetType),
      {},
      checked::CheckerDiagnosticProducer::Cast,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::InvalidOperation, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::none});
  return checked::CheckedFactsSourceRejected{zc::mv(failures), {}, {}};
}

checked::CheckedFactsSourceRejected rejectInvalidDynUpcast(const BodyProductionSite& site,
                                                           uint32_t ownerOrdinal,
                                                           identity::SemanticTypeId source,
                                                           identity::SemanticTypeId target) {
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::InvalidDynUpcast(),
      checked::CheckerDiagnosticStage::Body,
      site.node,
      site.key.sourceSpan.clone(),
      castArguments(source, target),
      {},
      checked::CheckerDiagnosticProducer::Cast,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::InvalidOperation, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerOrdinal, site.key.schemaPreorder, 0},
      zc::none});
  return checked::CheckedFactsSourceRejected{zc::mv(failures), {}, {}};
}

// ZOM4133 carries the scrutinee type and the type or shape of the pattern.
checked::CheckedFactsSourceRejected rejectMatchScrutineePatternMismatch(
    const BodyProductionSite& site, uint32_t ownerPreorder, identity::SemanticTypeId scrutineeType,
    checked::CheckerDisplayArgument&& pattern) {
  zc::Maybe<identity::SemanticIdentifier> noScrutineeAlias;
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  arguments.add(checked::CheckerDisplayArgument(
      checked::TypeDisplayArg{scrutineeType, zc::mv(noScrutineeAlias)}));
  arguments.add(zc::mv(pattern));
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::MatchScrutineePatternMismatch(),
      checked::CheckerDiagnosticStage::Body, site.node, site.key.sourceSpan.clone(),
      zc::mv(arguments), zc::mv(notes), checked::CheckerDiagnosticProducer::Condition,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::TypeMismatch, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

// ZOM4036: a call supplies a different number of arguments than the resolved
// callee declares. Both display arguments are plain counts, matching the
// projector contract (Count, Count).
checked::CheckedFactsSourceRejected rejectCallArgumentCount(const BodyProductionSite& site,
                                                            uint32_t ownerPreorder,
                                                            uint64_t expectedCount,
                                                            uint64_t actualCount) {
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  arguments.add(checked::CheckerDisplayArgument(checked::CountDisplayArg{expectedCount}));
  arguments.add(checked::CheckerDisplayArgument(checked::CountDisplayArg{actualCount}));
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::CallArgumentCountMismatch(), checked::CheckerDiagnosticStage::Body,
      site.node, site.key.sourceSpan.clone(), zc::mv(arguments), zc::mv(notes),
      checked::CheckerDiagnosticProducer::Call,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::TypeMismatch, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

// ZOM4035: explicit type arguments name a callee that is not generic.
checked::CheckedFactsSourceRejected rejectExplicitArgumentsRequireGeneric(
    const BodyProductionSite& site, uint32_t ownerPreorder) {
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::ExplicitTypeArgumentsRequireGenericCallee(),
      checked::CheckerDiagnosticStage::Body, site.node, site.key.sourceSpan.clone(),
      zc::mv(arguments), zc::mv(notes), checked::CheckerDiagnosticProducer::Call,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::InvalidOperation, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

// ZOM4016: wrong number of explicit type arguments.
checked::CheckedFactsSourceRejected rejectExplicitTypeArgumentCount(const BodyProductionSite& site,
                                                                    uint32_t ownerPreorder,
                                                                    uint64_t expectedCount,
                                                                    uint64_t actualCount) {
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  arguments.add(checked::CheckerDisplayArgument(checked::CountDisplayArg{expectedCount}));
  arguments.add(checked::CheckerDisplayArgument(checked::CountDisplayArg{actualCount}));
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::ExplicitTypeArgumentCountMismatch(),
      checked::CheckerDiagnosticStage::Body, site.node, site.key.sourceSpan.clone(),
      zc::mv(arguments), zc::mv(notes), checked::CheckerDiagnosticProducer::Call,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::TypeMismatch, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

// ZOM4014: a generic parameter has no inferred type argument. The display
// argument is the parametric type itself (Kind::Type).
checked::CheckedFactsSourceRejected rejectCannotInferTypeParameter(
    const BodyProductionSite& site, uint32_t ownerPreorder,
    identity::SemanticTypeId parameterType) {
  zc::Maybe<identity::SemanticIdentifier> noAlias;
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  arguments.add(
      checked::CheckerDisplayArgument(checked::TypeDisplayArg{parameterType, zc::mv(noAlias)}));
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::CannotInferTypeParameter(), checked::CheckerDiagnosticStage::Body,
      site.node, site.key.sourceSpan.clone(), zc::mv(arguments), zc::mv(notes),
      checked::CheckerDiagnosticProducer::Inference,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::FailedInference, false}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

// ZOM4010: value arguments infer conflicting types for one parameter.
checked::CheckedFactsSourceRejected rejectCannotUnifyTypes(const BodyProductionSite& site,
                                                           uint32_t ownerPreorder,
                                                           identity::SemanticTypeId first,
                                                           identity::SemanticTypeId second) {
  zc::Maybe<identity::SemanticIdentifier> noAliasFirst;
  zc::Maybe<identity::SemanticIdentifier> noAliasSecond;
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  arguments.add(
      checked::CheckerDisplayArgument(checked::TypeDisplayArg{first, zc::mv(noAliasFirst)}));
  arguments.add(
      checked::CheckerDisplayArgument(checked::TypeDisplayArg{second, zc::mv(noAliasSecond)}));
  arguments.add(checked::CheckerDisplayArgument(
      checked::ConstraintContextDisplayArg{checked::ConstraintReasonKind::Argument}));
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::CannotUnifyTypes(), checked::CheckerDiagnosticStage::Body, site.node,
      site.key.sourceSpan.clone(), zc::mv(arguments), zc::mv(notes),
      checked::CheckerDiagnosticProducer::Inference,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::TypeMismatch, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

// ZOM4022: a match on a closed enum domain does not cover every variant.
// The display argument carries the missing variant patterns, matching the
// checked-facts projector contract (Patterns).
checked::CheckedFactsSourceRejected rejectNonExhaustiveMatch(
    const BodyProductionSite& site, uint32_t ownerPreorder,
    zc::Vector<checked::PatternConstructor> missingPatterns) {
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  arguments.add(
      checked::CheckerDisplayArgument(checked::PatternsDisplayArg{zc::mv(missingPatterns)}));
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::CheckerNonExhaustiveMatch(),
      checked::CheckerDiagnosticStage::Exhaustiveness, site.node, site.key.sourceSpan.clone(),
      zc::mv(arguments), zc::mv(notes), checked::CheckerDiagnosticProducer::Exhaustiveness,
      checked::CheckerRecoveryPolicy(checked::NoRecoveryPolicy{}),
      checked::CheckerEmitterOrdinal{
          static_cast<uint8_t>(checked::CheckerDiagnosticStage::Exhaustiveness), ownerPreorder,
          site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

// ZOM4018: a concrete value assigned to an annotated dyn existential has no
// impl of the principal interface. Argument kinds are (Type, Definition),
// matching the checked-facts projector contract.
checked::CheckedFactsSourceRejected rejectTraitNotImplemented(const BodyProductionSite& site,
                                                              uint32_t ownerPreorder,
                                                              identity::SemanticTypeId concreteType,
                                                              identity::DefId interfaceDefinition) {
  zc::Maybe<identity::SemanticIdentifier> noConcreteAlias;
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  arguments.add(checked::CheckerDisplayArgument(
      checked::TypeDisplayArg{concreteType, zc::mv(noConcreteAlias)}));
  arguments.add(
      checked::CheckerDisplayArgument(checked::DefinitionDisplayArg{interfaceDefinition}));
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::CheckerTraitNotImplemented(), checked::CheckerDiagnosticStage::Body,
      site.node, site.key.sourceSpan.clone(), zc::mv(arguments), zc::mv(notes),
      checked::CheckerDiagnosticProducer::Obligation,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::FailedObligation, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

// ZOM4124: coherence has an impl of the principal interface for the concrete
// nominal, but the concrete type is generic (or the selected impl is), which
// the non-generic concrete-to-dyn erasure slice cannot lower. This is an
// unsupported-in-slice operation, not a missing trait obligation.
checked::CheckedFactsSourceRejected rejectGenericErasureUnsupported(
    const BodyProductionSite& site, uint32_t ownerPreorder, identity::SemanticTypeId concreteType,
    identity::DefId interfaceDefinition) {
  zc::Maybe<identity::SemanticIdentifier> noConcreteAlias;
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  arguments.add(checked::CheckerDisplayArgument(
      checked::TypeDisplayArg{concreteType, zc::mv(noConcreteAlias)}));
  arguments.add(
      checked::CheckerDisplayArgument(checked::DefinitionDisplayArg{interfaceDefinition}));
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::GenericConcreteDynErasureUnsupported(),
      checked::CheckerDiagnosticStage::Body, site.node, site.key.sourceSpan.clone(),
      zc::mv(arguments), zc::mv(notes), checked::CheckerDiagnosticProducer::Obligation,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::InvalidOperation, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

checked::CheckedFactsSourceRejected rejectInvalidBinaryOperands(
    const BodyProductionSite& site, uint32_t ownerPreorder,
    const InvalidBinaryOperandTypes& operands) {
  zc::Maybe<identity::SemanticIdentifier> noLeftAlias;
  zc::Maybe<identity::SemanticIdentifier> noRightAlias;
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  arguments.add(checked::CheckerDisplayArgument(
      checked::OperatorDisplayArg{OperatorKind(operands.operation)}));
  arguments.add(checked::CheckerDisplayArgument(
      checked::TypeDisplayArg{operands.leftType, zc::mv(noLeftAlias)}));
  arguments.add(checked::CheckerDisplayArgument(
      checked::TypeDisplayArg{operands.rightType, zc::mv(noRightAlias)}));
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  const auto diagnostic = operands.isComparison
                              ? checked::CheckerErrorId::InvalidComparisonOperands()
                              : checked::CheckerErrorId::InvalidBinaryOperands();
  failures.add(checked::CheckerFailureRef{
      diagnostic, checked::CheckerDiagnosticStage::Body, site.node, site.key.sourceSpan.clone(),
      zc::mv(arguments), zc::mv(notes), checked::CheckerDiagnosticProducer::Operator,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::InvalidOperation, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

// ZOM4132: a unary operator the operand type does not support (e.g. logical
// not on an integer). The display arguments are (Operator, Type), matching the
// checked-facts projector contract.
checked::CheckedFactsSourceRejected rejectInvalidUnaryOperands(
    const BodyProductionSite& site, uint32_t ownerPreorder,
    const InvalidUnaryOperandTypes& operands) {
  zc::Maybe<identity::SemanticIdentifier> noOperandAlias;
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  arguments.add(checked::CheckerDisplayArgument(
      checked::OperatorDisplayArg{OperatorKind(operands.operation)}));
  arguments.add(checked::CheckerDisplayArgument(
      checked::TypeDisplayArg{operands.operandType, zc::mv(noOperandAlias)}));
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::InvalidUnaryOperands(), checked::CheckerDiagnosticStage::Body,
      site.node, site.key.sourceSpan.clone(), zc::mv(arguments), zc::mv(notes),
      checked::CheckerDiagnosticProducer::Operator,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::InvalidOperation, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

// ZOM4031: a postfix increment/decrement on a non-numeric operand (bool, char,
// str, unit, or an aggregate). The display argument is (Type), matching the
// checked-facts projector contract. Float operands are a capability gap (the
// desugaring uses integer literal 1, not 1.0) and keep the ZOM4099 drain.
checked::CheckedFactsSourceRejected rejectPostfixUpdateRequiresNumeric(
    const BodyProductionSite& site, uint32_t ownerPreorder, identity::SemanticTypeId operandType) {
  zc::Maybe<identity::SemanticIdentifier> noOperandAlias;
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  arguments.add(checked::CheckerDisplayArgument(
      checked::TypeDisplayArg{operandType, zc::mv(noOperandAlias)}));
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::PostfixUpdateRequiresNumeric(),
      checked::CheckerDiagnosticStage::Body, site.node, site.key.sourceSpan.clone(),
      zc::mv(arguments), zc::mv(notes), checked::CheckerDiagnosticProducer::Operator,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::InvalidOperation, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

checked::CheckedFactsSourceRejected rejectUnsupportedBinaryOperator(const BodyProductionSite& site,
                                                                    uint32_t ownerPreorder,
                                                                    PrimitiveOperation operation) {
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  arguments.add(
      checked::CheckerDisplayArgument(checked::OperatorDisplayArg{OperatorKind(operation)}));
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::BinaryOperatorSemanticsUnavailable(),
      checked::CheckerDiagnosticStage::Body, site.node, site.key.sourceSpan.clone(),
      zc::mv(arguments), zc::mv(notes), checked::CheckerDiagnosticProducer::Operator,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::InvalidOperation, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

checked::CheckedFactsSourceRejected rejectUnsupportedInherentMethodCall(
    const BodyProductionSite& site, uint32_t ownerPreorder,
    identity::DeclaredDefinitionName methodName) {
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  arguments.add(checked::CheckerDisplayArgument(
      checked::DeclaredDefinitionNameDisplayArg{zc::mv(methodName)}));
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::MethodCallSemanticsUnavailable(),
      checked::CheckerDiagnosticStage::Body, site.node, site.key.sourceSpan.clone(),
      zc::mv(arguments), zc::mv(notes), checked::CheckerDiagnosticProducer::Call,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::InvalidOperation, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

/// \brief Rejects a well-typed value reference that the lowered body surface
/// cannot materialize (a module-level/imported symbol read) with ZOM4099. The
/// construct is valid source; only code generation for it is unimplemented.
checked::CheckedFactsSourceRejected rejectUnsupportedFunctionBodyConstruct(
    const BodyProductionSite& site, uint32_t ownerPreorder) {
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::FunctionBodySemanticsUnavailable(),
      checked::CheckerDiagnosticStage::Body, site.node, site.key.sourceSpan.clone(),
      zc::mv(arguments), zc::mv(notes), checked::CheckerDiagnosticProducer::Inference,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::InvalidOperation, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

/// \brief Builds an aggregate-literal source rejection (ZOM4048 unknown field,
/// ZOM4049 missing field, or ZOM4131 duplicate field). The display argument is
/// the source property name for the identifier-arg codes and the field
/// definition for ZOM4049.
checked::CheckedFactsSourceRejected rejectAggregateLiteralField(
    const BodyProductionSite& site, uint32_t ownerPreorder, checked::CheckerErrorId diagnostic,
    zc::Vector<checked::CheckerDisplayArgument>&& arguments) {
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      diagnostic, checked::CheckerDiagnosticStage::Body, site.node, site.key.sourceSpan.clone(),
      zc::mv(arguments), zc::mv(notes), checked::CheckerDiagnosticProducer::Aggregate,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::InvalidOperation, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

checked::CheckedFactsSourceRejected rejectArrayElementTypeMismatch(
    const BodyProductionSite& site, uint32_t ownerPreorder,
    const ArrayLiteralElementMismatch& mismatch) {
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  arguments.add(
      checked::CheckerDisplayArgument(checked::TypeDisplayArg{mismatch.expected, zc::none}));
  arguments.add(
      checked::CheckerDisplayArgument(checked::TypeDisplayArg{mismatch.actual, zc::none}));
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::ArrayElementTypeMismatch(),
      checked::CheckerDiagnosticStage::Body,
      site.node,
      site.key.sourceSpan.clone(),
      zc::mv(arguments),
      {},
      checked::CheckerDiagnosticProducer::Aggregate,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::TypeMismatch, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, mismatch.index},
      zc::none});
  return checked::CheckedFactsSourceRejected{zc::mv(failures), {}, {}};
}

checked::CheckedFactsSourceRejected rejectConstantArithmeticFailure(const BodyProductionSite& site,
                                                                    uint32_t ownerPreorder,
                                                                    PrimitiveOperation operation) {
  constexpr auto stage = checked::CheckerDiagnosticStage::ConstantEvaluation;
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  arguments.add(
      checked::CheckerDisplayArgument(checked::OperatorDisplayArg{OperatorKind(operation)}));
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::ConstantArithmeticFailure(),
      stage,
      site.node,
      site.key.sourceSpan.clone(),
      zc::mv(arguments),
      {},
      checked::CheckerDiagnosticProducer::Constant,
      checked::CheckerRecoveryPolicy(checked::CreateRootRecoveryPolicy{
          checked::CheckerRecoveryClass::InvalidOperation, false}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(stage), ownerPreorder,
                                     site.key.schemaPreorder, 0},
      zc::none});
  return checked::CheckedFactsSourceRejected{zc::mv(failures), {}, {}};
}

checked::CheckedFactsSourceRejected rejectConstantArrayLengthMismatch(
    const BodyProductionSite& site, uint32_t ownerPreorder, uint64_t expectedLength,
    uint64_t actualLength) {
  constexpr auto stage = checked::CheckerDiagnosticStage::ConstantEvaluation;
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  arguments.add(checked::CheckerDisplayArgument(checked::CountDisplayArg{expectedLength}));
  arguments.add(checked::CheckerDisplayArgument(checked::CountDisplayArg{actualLength}));
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::ConstantArrayLengthMismatch(),
      stage,
      site.node,
      site.key.sourceSpan.clone(),
      zc::mv(arguments),
      {},
      checked::CheckerDiagnosticProducer::Constant,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::TypeMismatch, false}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(stage), ownerPreorder,
                                     site.key.schemaPreorder, 0},
      zc::none});
  return checked::CheckedFactsSourceRejected{zc::mv(failures), {}, {}};
}

checked::CheckedFactsSourceRejected rejectNonUnionErrorOperator(
    const BodyProductionSite& site, uint32_t ownerPreorder, identity::SemanticTypeId operandType,
    ast::PostfixOperatorKind operation) {
  zc::Maybe<identity::SemanticIdentifier> noAlias;
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  arguments.add(
      checked::CheckerDisplayArgument(checked::TypeDisplayArg{operandType, zc::mv(noAlias)}));
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  const auto diagnostic = operation == ast::PostfixOperatorKind::ErrorPropagate
                              ? checked::CheckerErrorId::ErrorPropagateNonUnion()
                              : checked::CheckerErrorId::ErrorUnwrapNonUnion();
  failures.add(checked::CheckerFailureRef{
      diagnostic, checked::CheckerDiagnosticStage::Body, site.node, site.key.sourceSpan.clone(),
      zc::mv(arguments), zc::mv(notes), checked::CheckerDiagnosticProducer::ErrorOperator,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::InvalidOperation, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

// ZOM4025: error propagation produces a residual type that the enclosing
// raises clause does not accept. The two display arguments are the residual
// type and the enclosing raises type, matching the checked-facts projector
// contract (Type, Type).
checked::CheckedFactsSourceRejected rejectErrorPropagateOutsideRaises(
    const BodyProductionSite& site, uint32_t ownerPreorder, identity::SemanticTypeId residual,
    identity::SemanticTypeId enclosingRaises) {
  zc::Maybe<identity::SemanticIdentifier> noResidualAlias;
  zc::Maybe<identity::SemanticIdentifier> noRaisesAlias;
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  arguments.add(
      checked::CheckerDisplayArgument(checked::TypeDisplayArg{residual, zc::mv(noResidualAlias)}));
  arguments.add(checked::CheckerDisplayArgument(
      checked::TypeDisplayArg{enclosingRaises, zc::mv(noRaisesAlias)}));
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::ErrorPropagateOutsideRaises(), checked::CheckerDiagnosticStage::Body,
      site.node, site.key.sourceSpan.clone(), zc::mv(arguments), zc::mv(notes),
      checked::CheckerDiagnosticProducer::ErrorOperator,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::InvalidOperation, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

// ZOM4033: a postfix error operator was applied to a degenerate union with
// fewer than two alternatives. No display arguments, matching the
// checked-facts projector contract (empty).
checked::CheckedFactsSourceRejected rejectErrorUnionEmpty(const BodyProductionSite& site,
                                                          uint32_t ownerPreorder) {
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::ErrorUnionEmpty(), checked::CheckerDiagnosticStage::Body, site.node,
      site.key.sourceSpan.clone(), zc::mv(arguments), zc::mv(notes),
      checked::CheckerDiagnosticProducer::ErrorOperator,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::InvalidOperation, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

inference::RecoveryClass inferenceRecoveryClass(checked::CheckerRecoveryClass recovery) noexcept {
  switch (recovery) {
    case checked::CheckerRecoveryClass::TypeMismatch:
      return inference::RecoveryClass::TypeMismatch;
    case checked::CheckerRecoveryClass::InvalidOperation:
      return inference::RecoveryClass::InvalidOperation;
    case checked::CheckerRecoveryClass::InvalidTypeExpression:
      return inference::RecoveryClass::InvalidTypeExpression;
    case checked::CheckerRecoveryClass::FailedObligation:
      return inference::RecoveryClass::FailedObligation;
    case checked::CheckerRecoveryClass::FailedProjection:
      return inference::RecoveryClass::FailedProjection;
    case checked::CheckerRecoveryClass::FailedInference:
      return inference::RecoveryClass::FailedInference;
  }
  ZC_UNREACHABLE;
}

zc::OneOf<checked::CheckedFactsSourceRejected, checked::CheckedFactsInvariantRejected>
attachRecoveryLedger(checked::CheckedFactsSourceRejected&& rejection,
                     const BodyCheckingInput& input,
                     const identity::RegistryBrandIssuer& factStoreBrands) {
  if (rejection.failures.size() != 1 || rejection.recoveryLedgers.size() != 0) {
    return rejectInvariant(signature::CheckerInvariantKind::InferenceLifecycle,
                           input.boundModule.module(), 0);
  }
  auto& failure = rejection.failures[0];
  auto initializer = initializerOwner(input.boundModule, failure.primaryNode);
  // A failing node is owned by an initializer, or by a callable body. The two
  // recognized body positions are a return value and a condition expression;
  // both recover against the enclosing callable, so fall back to the enclosing
  // function when the node is neither an initializer nor a return value. An
  // ambiguous or absent owner still fails closed below.
  auto callable = returnValueOwner(input.boundModule, failure.primaryNode);
  if (initializer == zc::none && callable == zc::none) {
    callable = enclosingBodyOwner(input.boundModule, failure.primaryNode);
  }
  if ((initializer == zc::none) == (callable == zc::none) ||
      !failure.recoveryPolicy.variant().is<checked::CreateRootRecoveryPolicy>()) {
    return rejectInvariant(signature::CheckerInvariantKind::InferenceLifecycle,
                           input.boundModule.module(), failure.emitterOrdinal.siteSchemaPreorder,
                           zc::none, failure.primaryNode, failure.primarySpan.clone());
  }
  const auto& recoveryPolicy =
      failure.recoveryPolicy.variant().get<checked::CreateRootRecoveryPolicy>();

  identity::DefId ownerDefinition;
  bool initializerOwnerKind = false;
  ZC_IF_SOME(definition, initializer) {
    ownerDefinition = definition;
    initializerOwnerKind = true;
  }
  ZC_IF_SOME(definition, callable) { ownerDefinition = definition; }
  auto created = inference::InferenceRecoveryContext::create(
      input.identities, factStoreBrands, input.boundModule.parsedModule().source(),
      initializerOwnerKind ? inference::InferenceOwner::initializer(ownerDefinition)
                           : inference::InferenceOwner::callableBody(ownerDefinition));
  if (created.is<inference::InferenceRecoveryRejected>()) {
    return rejectRecoveryInvariant(zc::mv(created).get<inference::InferenceRecoveryRejected>());
  }
  auto context = zc::mv(created).get<zc::Own<inference::InferenceRecoveryContext>>();
  auto issued = context->issueRoot(failure.emitterOrdinal, failure.primaryNode, failure.primarySpan,
                                   inferenceRecoveryClass(recoveryPolicy.recoveryClass));
  if (issued.is<inference::InferenceRecoveryRejected>()) {
    return rejectRecoveryInvariant(zc::mv(issued).get<inference::InferenceRecoveryRejected>());
  }
  failure.recovery = zc::mv(issued).get<checked::TypeErrorId>();
  auto finished = context->finish();
  if (finished.is<inference::InferenceRecoveryRejected>()) {
    return rejectRecoveryInvariant(zc::mv(finished).get<inference::InferenceRecoveryRejected>());
  }
  if (!finished.is<inference::InferenceRecoveryRecovered>()) {
    return rejectInvariant(signature::CheckerInvariantKind::InferenceLifecycle,
                           input.boundModule.module(), failure.emitterOrdinal.siteSchemaPreorder);
  }
  rejection.recoveryLedgers.add(
      zc::mv(finished).get<inference::InferenceRecoveryRecovered>().ledger);
  return zc::mv(rejection);
}

zc::Maybe<checked::CheckedFactsInvariantRejected> sealBodyProjectionFailure(
    signature::SignatureSourceFailureRef& failure, ast::NodeId annotation,
    const BodyCheckingInput& input, const identity::RegistryBrandIssuer& factStoreBrands) {
  using Diagnostic = signature::SignatureSourceDiagnostic;
  if (failure.diagnostic != Diagnostic::NoAssociatedTypeProjection &&
      failure.diagnostic != Diagnostic::AmbiguousAssociatedTypeProjection) {
    return zc::none;
  }
  const auto& boundModule = input.boundModule;
  const auto owner = enclosingBodyOwner(boundModule, annotation);
  if (owner == zc::none) return zc::none;

  const auto reject = [&] {
    return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, boundModule.module(),
                           failure.emitterOrdinal.siteSchemaPreorder, zc::none, failure.primaryNode,
                           failure.primarySpan.clone());
  };
  const auto ownerOrdinal = definitionPreorder(boundModule, ZC_ASSERT_NONNULL(owner));
  if (ownerOrdinal == zc::none || failure.arguments.size() != 2) return reject();

  zc::Vector<identity::DefId> importedDefinitions;
  const auto authorizeImport = [&](identity::DefId definition) {
    if (input.importedSignatures.lookupDefinition(definition) != zc::none ||
        input.importedSignatures.supportDefinition(definition) != zc::none) {
      importedDefinitions.add(definition);
    }
  };
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  const auto& first = failure.arguments[0].variant();
  const auto& second = failure.arguments[1].variant();
  if (failure.diagnostic == Diagnostic::NoAssociatedTypeProjection) {
    if (!first.is<signature::SignatureDefinitionDisplayArg>()) return reject();
    const auto definition = first.get<signature::SignatureDefinitionDisplayArg>().definition;
    authorizeImport(definition);
    arguments.add(checked::CheckerDisplayArgument(checked::DefinitionDisplayArg{definition}));
  } else {
    if (!first.is<signature::SignatureIdentifierDisplayArg>()) return reject();
    arguments.add(checked::CheckerDisplayArgument(checked::IdentifierDisplayArg{
        first.get<signature::SignatureIdentifierDisplayArg>().identifier.clone()}));
  }
  if (!second.is<signature::SignatureTypeDisplayArg>()) return reject();
  arguments.add(checked::CheckerDisplayArgument(
      checked::TypeDisplayArg{second.get<signature::SignatureTypeDisplayArg>().type, zc::none}));

  zc::Vector<checked::CheckerNoteRef> notes(failure.associatedTypeCandidates.size());
  for (const auto candidate : failure.associatedTypeCandidates) {
    auto declaration = input.identities.definitionDeclaration(candidate);
    if (declaration == zc::none) return reject();
    authorizeImport(candidate);
    notes.add(checked::CheckerNoteRef{checked::CheckerNoteId::AssociatedTypeCandidateHere(),
                                      ZC_ASSERT_NONNULL(declaration).source.clone(),
                                      {},
                                      candidate});
  }
  constexpr auto stage = checked::CheckerDiagnosticStage::Body;
  const auto diagnostic = failure.diagnostic == Diagnostic::NoAssociatedTypeProjection
                              ? checked::CheckerErrorId::NoAssociatedTypeProjection()
                              : checked::CheckerErrorId::AmbiguousAssociatedTypeProjection();
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(
      checked::CheckerFailureRef{diagnostic,
                                 stage,
                                 failure.primaryNode,
                                 failure.primarySpan.clone(),
                                 zc::mv(arguments),
                                 zc::mv(notes),
                                 checked::CheckerDiagnosticProducer::Projection,
                                 checked::CheckerRecoveryPolicy(checked::CreateRootRecoveryPolicy{
                                     checked::CheckerRecoveryClass::FailedProjection, true}),
                                 {static_cast<uint8_t>(stage), ZC_ASSERT_NONNULL(ownerOrdinal),
                                  failure.emitterOrdinal.siteSchemaPreorder, 0},
                                 zc::none});
  auto ledgered = attachRecoveryLedger(
      checked::CheckedFactsSourceRejected{zc::mv(failures), {}, {}}, input, factStoreBrands);
  if (ledgered.is<checked::CheckedFactsInvariantRejected>()) {
    return zc::mv(ledgered).get<checked::CheckedFactsInvariantRejected>();
  }
  auto& rejection = ledgered.get<checked::CheckedFactsSourceRejected>();
  const auto& parsed = boundModule.parsedModule();
  const checked::CheckedFactsVerificationInput verification{
      boundModule.semanticContext(),
      boundModule.semanticFingerprint(),
      boundModule.module(),
      parsed.source(),
      parsed.contentDigest(),
      parsed.receipt(),
      input.signatureFacts.revision(),
      input.importedSignatures.revision(),
      input.coherence.revision(),
      input.semanticOptions,
      input.requirements.nodeRequirements(),
      input.requirements.definitionRequirements(),
      input.requirements.captureRequirements(),
      importedDefinitions.asPtr(),
      {},
      rejection.failures.asPtr(),
      boundModule.definitions().ownerLocalBindings(),
      boundModule.definitions().anonymousEntities(),
      input.identities,
      input.semanticTypes};
  auto verified = checked::VerifiedBodyProjectionFailure::verify(zc::mv(rejection), verification);
  if (verified == zc::none) return reject();
  failure.bodyProjection = zc::mv(verified);
  return zc::none;
}

/// \brief Resolves nominal aggregate locals passed by value to direct calls.
bool isByValueNominalLocalArgument(const BodyCheckingInput& input, ast::NodeId argument,
                                   identity::SemanticTypeId argumentType) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(argument) || tree.node(argument).kind != ast::SyntaxKind::IdentExpr) {
    return false;
  }
  if (resolvedOwnerLocal(input.boundModule.bindings(), argument) == zc::none) { return false; }
  auto lookup = input.semanticTypes.get(argumentType);
  if (!lookup.is<type::SemanticTypeLookup>()) return false;
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  if (!data.is<type::semantic::NominalTypeData>()) { return false; }
  const auto& nominal = data.get<type::semantic::NominalTypeData>();
  if (nominal.arguments.size() != 0) return false;
  ZC_IF_SOME(definition, input.identities.definition(nominal.definition)) {
    const auto kind = definition.record().kind();
    return kind == identity::DefinitionKind::Struct || kind == identity::DefinitionKind::Enum;
  }
  return false;
}

/// \brief True when a direct-call argument is an owner local of scalar i32 type,
/// the admitted by-value scalar-local argument carrier. Only the semantic
/// argument kind is decided here; the local's literal-only initializer shape is
/// checked by the HIR capability gate. Resolving through an owner local excludes
/// globals and imported symbols, which keep the ZOM4125 drain.
bool isScalarOwnerLocalArgument(const BodyCheckingInput& input, ast::NodeId argument,
                                identity::SemanticTypeId argumentType) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(argument) || tree.node(argument).kind != ast::SyntaxKind::IdentExpr) {
    return false;
  }
  if (resolvedOwnerLocal(input.boundModule.bindings(), argument) == zc::none) { return false; }
  auto lookup = input.semanticTypes.get(argumentType);
  if (!lookup.is<type::SemanticTypeLookup>()) return false;
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  if (!data.is<type::semantic::PrimitiveTypeData>()) return false;
  const auto kind = data.get<type::semantic::PrimitiveTypeData>().kind;
  return kind == type::semantic::PrimitiveKind::I32 || kind == type::semantic::PrimitiveKind::Bool;
}

/// \brief True when a direct-call argument is an owner local whose declared
/// type is an existential (`dyn Trait`), the admitted stored-erase argument
/// carrier. The local's initializer shape and erasure fact are checked by the
/// HIR capability gate; here only the semantic argument kind is decided so the
/// call fact records the existential argument instead of draining the call as
/// an unlowered local read.
bool isExistentialOwnerLocalArgument(const BodyCheckingInput& input, ast::NodeId argument,
                                     identity::SemanticTypeId argumentType) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(argument) || tree.node(argument).kind != ast::SyntaxKind::IdentExpr) {
    return false;
  }
  if (resolvedOwnerLocal(input.boundModule.bindings(), argument) == zc::none) { return false; }
  auto lookup = input.semanticTypes.get(argumentType);
  if (!lookup.is<type::SemanticTypeLookup>()) return false;
  return lookup.get<type::SemanticTypeLookup>().data().is<type::semantic::ExistentialTypeData>();
}

/// \brief Source name of a method call whose callee is a member expression, or
/// none when the callee is not one.
///
/// Two shapes reach the capability rail through this resolver. An
/// interface-qualified call `I::m(receiver, ...)` names its dispatch target
/// statically and passes the receiver as the first argument (Ch.09 Section 9.5.3). A
/// dot call on a receiver that is neither an owner local nor a callable
/// parameter - an aggregate literal, a field projection, or a call result -
/// also has no admitted lowering shape. Both are legal source the body slice
/// cannot lower, so resolving the spelled name keeps the site on the
/// ZOM4125/ZOM4099 capability rail instead of reaching the missing-fact
/// invariant.
zc::Maybe<identity::DeclaredDefinitionName> memberCallName(const BodyCheckingInput& input,
                                                           ast::NodeId callNode) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(callNode) || tree.node(callNode).kind != ast::SyntaxKind::CallExpression) {
    return zc::none;
  }
  const ast::NodeId callee(tree.node(callNode).payload.words[ast::kCallExpressionCalleeWord]);
  if (!tree.contains(callee) || tree.node(callee).kind != ast::SyntaxKind::MemberExpression) {
    return zc::none;
  }
  const auto& member = tree.node(callee);
  return identity::DeclaredDefinitionName::fromSource(
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord])));
}

/// \brief Attaches a ZOM4125 recovery ledger for a method-call site, resolving
/// its enclosing callable owner exactly like the binary-operator rail.
///
/// The emitter ordinal must name the real enclosing body owner; hardcoding
/// ordinal zero makes the recovery issuer reject the root and collapse the
/// honest capability diagnostic back into an invariant. A site with no
/// resolvable body owner keeps its existing invariant rejection.
zc::OneOf<checked::CheckedFactsSourceRejected, checked::CheckedFactsInvariantRejected>
rejectMethodCallCapability(const BodyProductionSite& site, const BodyCheckingInput& input,
                           const identity::RegistryBrandIssuer& factStoreBrands,
                           zc::Maybe<identity::DeclaredDefinitionName>&& methodName) {
  ZC_IF_SOME(name, methodName) {
    ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
      ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
        return attachRecoveryLedger(
            rejectUnsupportedInherentMethodCall(site, ownerOrdinal, zc::mv(name)), input,
            factStoreBrands);
      }
    }
  }
  zc::Vector<uint32_t> structuralPath;
  structuralPath.add(static_cast<uint32_t>(site.primaryGroup));
  return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact,
                         input.boundModule.module(), site.key.schemaPreorder, zc::none, site.node,
                         site.key.sourceSpan.clone(), zc::mv(structuralPath));
}

/// \brief Projects an unsupported body construct to its source diagnostic.
zc::Maybe<BodyCheckingResult> drainUnsupportedBodyConstruct(
    const BodyProductionSite& site, const BodyCheckingInput& input,
    const identity::RegistryBrandIssuer& factStoreBrands) {
  ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
    ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
      return zc::Maybe<BodyCheckingResult>(attachRecoveryLedger(
          rejectUnsupportedFunctionBodyConstruct(site, ownerOrdinal), input, factStoreBrands));
    }
  }
  return zc::none;
}

// ZOM4024: a write targets an immutable definition. The display argument is the
// offending definition's source identifier (a local name or a struct field
// name), matching the checked-facts projector contract (Identifier, Body,
// Mutation, InvalidOperation).
checked::CheckedFactsSourceRejected rejectCannotMutateImmutableVariable(
    const BodyProductionSite& site, uint32_t ownerPreorder,
    zc::Maybe<identity::SemanticIdentifier> immutableName) {
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  ZC_IF_SOME(name, immutableName) {
    arguments.add(checked::CheckerDisplayArgument(checked::IdentifierDisplayArg{zc::mv(name)}));
  }
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::CannotMutateImmutableVariable(),
      checked::CheckerDiagnosticStage::Body, site.node, site.key.sourceSpan.clone(),
      zc::mv(arguments), zc::mv(notes), checked::CheckerDiagnosticProducer::Mutation,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::InvalidOperation, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

// ZOM4191: a shared or mutable borrow (or explicit address-of operand) targets
// a `const` binding, which is never a place and has no address identity.
checked::CheckedFactsSourceRejected rejectConstantAddressUnavailable(
    const BodyProductionSite& site, uint32_t ownerPreorder,
    zc::Maybe<identity::SemanticIdentifier> constantName) {
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  ZC_IF_SOME(name, constantName) {
    arguments.add(checked::CheckerDisplayArgument(checked::IdentifierDisplayArg{zc::mv(name)}));
  }
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::ConstantAddressUnavailable(),
      checked::CheckerDiagnosticStage::Body,
      site.node,
      site.key.sourceSpan.clone(),
      zc::mv(arguments),
      {},
      checked::CheckerDiagnosticProducer::Mutation,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::InvalidOperation, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::none});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

// ZOM4151: a shared access to an immutable module binding whose type does not
// prove `Sync` crosses a task-capable crate boundary.
checked::CheckedFactsSourceRejected rejectCrossTaskShareNotSync(const BodyProductionSite& site,
                                                                uint32_t ownerPreorder) {
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::CrossTaskShareNotSync(),
      checked::CheckerDiagnosticStage::Body,
      site.node,
      site.key.sourceSpan.clone(),
      {},
      {},
      checked::CheckerDiagnosticProducer::Call,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::InvalidOperation, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::none});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

zc::Maybe<BodyCheckingResult> checkImmutableModuleSyncAccess(
    const BodyCheckingInput& input, const BodyProductionSite& site, identity::DefId definition,
    const identity::RegistryBrandIssuer& factStoreBrands) {
  if (!input.crateTaskCapable) return zc::none;
  auto record = input.identities.definition(definition);
  if (record == zc::none) return zc::none;
  bool immutableModuleLet = false;
  ZC_IF_SOME(entry, record) {
    immutableModuleLet = entry.record().kind() == identity::DefinitionKind::Static;
  }
  if (!immutableModuleLet) return zc::none;
  auto valueSignature =
      valueSignatureOf(input.signatureFacts, &input.importedSignatures, definition);
  if (valueSignature == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(valueSignature).mutability != signature::Mutability::Const) {
    return zc::none;
  }
  const auto subject = ZC_ASSERT_NONNULL(valueSignature).type;
  auto proofInput = marker::MarkerProofInput::from(input);
  if (proofInput == zc::none) {
    return BodyCheckingResult(rejectInvariant(signature::CheckerInvariantKind::InvalidFact,
                                              input.boundModule.module(), site.key.schemaPreorder,
                                              zc::none, site.node, site.key.sourceSpan.clone(),
                                              factPath(site.primaryGroup)));
  }
  ZC_IF_SOME(value, proofInput) {
    marker::MarkerProofEngine engine(zc::mv(value));
    const auto syncMarker = input.standardMarkers.definition(source::core::CoreSemanticRole::Sync);
    auto proof = engine.prove(syncMarker, subject);
    if (proof.is<marker::MarkerProofPositive>()) return zc::none;
    if (proof.is<marker::MarkerProofInvariantRejected>()) {
      auto rejected = zc::mv(proof).get<marker::MarkerProofInvariantRejected>();
      return BodyCheckingResult(checked::CheckedFactsInvariantRejected{zc::mv(rejected.failures)});
    }
  }
  ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
    ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
      auto rejection = rejectCrossTaskShareNotSync(site, ownerOrdinal);
      auto ledgered = attachRecoveryLedger(zc::mv(rejection), input, factStoreBrands);
      if (ledgered.is<checked::CheckedFactsInvariantRejected>()) {
        return BodyCheckingResult(zc::mv(ledgered).get<checked::CheckedFactsInvariantRejected>());
      }
      return BodyCheckingResult(zc::mv(ledgered).get<checked::CheckedFactsSourceRejected>());
    }
  }
  return BodyCheckingResult(rejectInvariant(signature::CheckerInvariantKind::InvalidFact,
                                            input.boundModule.module(), site.key.schemaPreorder,
                                            zc::none, site.node, site.key.sourceSpan.clone(),
                                            factPath(site.primaryGroup)));
}

// ZOM4120 / ZOM4037: an enum pattern names nothing that exists. An unknown
// qualifier is an unresolved type name; an unknown member is a member lookup
// against the enum the qualifier resolved to, so it names both the member and
// the enum. Both are reported at the exhaustiveness stage because that is where
// the arm pattern was resolved, and both point at the pattern that named it,
// matching the checked-facts projector contract (Identifier for the qualifier,
// Identifier and Type for the member).
checked::CheckedFactsSourceRejected rejectEnumPatternName(const BodyProductionSite& site,
                                                          uint32_t ownerPreorder,
                                                          const EnumPatternResolution& resolution,
                                                          ast::NodeId patternNode,
                                                          identity::SourceSpan patternSpan) {
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  ZC_IF_SOME(name, resolution.name) {
    arguments.add(checked::CheckerDisplayArgument(checked::IdentifierDisplayArg{name.clone()}));
    if (resolution.miss == EnumPatternMiss::kUnknownMember) {
      ZC_IF_SOME(enumType, resolution.enumType) {
        zc::Maybe<identity::SemanticIdentifier> noAlias;
        arguments.add(
            checked::CheckerDisplayArgument(checked::TypeDisplayArg{enumType, zc::mv(noAlias)}));
      }
    }
  }
  const auto diagnostic = resolution.miss == EnumPatternMiss::kUnknownQualifier
                              ? checked::CheckerErrorId::TypeNameUnresolved()
                              : checked::CheckerErrorId::MemberNotFound();
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      diagnostic, checked::CheckerDiagnosticStage::Exhaustiveness, patternNode, zc::mv(patternSpan),
      zc::mv(arguments), zc::mv(notes), checked::CheckerDiagnosticProducer::Exhaustiveness,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::InvalidOperation, true}),
      checked::CheckerEmitterOrdinal{
          static_cast<uint8_t>(checked::CheckerDiagnosticStage::Exhaustiveness), ownerPreorder,
          site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

/// \brief Rejects the bounded conditional-local-write diamond's definite
/// assignment violations in one batch: ZOM4024 for every extra immutable write
/// on an arm path, and ZOM4093 (with a ZOM4094 note at the binding) for the
/// trailing join read an empty arm leaves uninitialized. Reporting the join
/// read at this pre-pass keeps both errors in a single rejection; the MIR
/// ownership rail remains the backstop for shapes beyond the bounded slice.
zc::Maybe<BodyCheckingResult> rejectBoundedDiamondDefiniteAssignment(
    const BodyCheckingInput& input, const LocalWriteRegistry& registry,
    const identity::RegistryBrandIssuer& factStoreBrands) {
  if (registry.diamondExtraWrites.empty() && registry.diamondUninitReads.empty()) {
    return zc::none;
  }
  const auto& boundModule = input.boundModule;
  const auto& tree = boundModule.tree();
  const auto& parsedModule = boundModule.parsedModule();

  zc::Vector<checked::CheckerFailureRef> failures;
  zc::Vector<checked::FrozenRecoveryLedger> ledgers;
  uint32_t itemOrdinal = 0;
  // Wraps one failure as a one-failure rejection, attaches its recovery ledger
  // through the standard lifecycle, and collects the annotated pair.
  auto collect = [&](checked::CheckerFailureRef&& failure) -> bool {
    zc::Vector<checked::CheckerFailureRef> single;
    single.add(zc::mv(failure));
    auto ledgered = attachRecoveryLedger(
        checked::CheckedFactsSourceRejected{zc::mv(single),
                                            zc::Vector<checked::CheckerAdvisoryRef>(),
                                            zc::Vector<checked::FrozenRecoveryLedger>()},
        input, factStoreBrands);
    if (ledgered.is<checked::CheckedFactsInvariantRejected>()) { return false; }
    auto& rejected = ledgered.get<checked::CheckedFactsSourceRejected>();
    if (rejected.failures.size() != 1 || rejected.recoveryLedgers.size() != 1) { return false; }
    failures.add(zc::mv(rejected.failures[0]));
    ledgers.add(zc::mv(rejected.recoveryLedgers[0]));
    return true;
  };
  auto makeFailure = [&](ast::NodeId node, identity::SourceSpan&& span,
                         checked::CheckerErrorId diagnostic,
                         zc::Vector<checked::CheckerDisplayArgument> arguments,
                         zc::Vector<checked::CheckerNoteRef> notes,
                         uint32_t ownerPreorder) -> checked::CheckerFailureRef {
    zc::Maybe<checked::TypeErrorId> noRecovery;
    return checked::CheckerFailureRef{
        diagnostic,
        checked::CheckerDiagnosticStage::Body,
        node,
        zc::mv(span),
        zc::mv(arguments),
        zc::mv(notes),
        checked::CheckerDiagnosticProducer::Mutation,
        checked::CheckerRecoveryPolicy(checked::CreateRootRecoveryPolicy{
            checked::CheckerRecoveryClass::InvalidOperation, true}),
        checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                       ownerPreorder, ownerPreorder, itemOrdinal++},
        zc::mv(noRecovery)};
  };

  for (const auto& extra : registry.diamondExtraWrites) {
    ZC_IF_SOME(ownerPreorder, definitionPreorder(boundModule, extra.owner)) {
      ZC_IF_SOME(writeSpan, parsedModule.spanFor(tree.node(extra.assignment).range)) {
        const ast::NodeId lhs(
            tree.node(extra.assignment).payload.words[ast::kAssignmentExprLhsWord]);
        ZC_IF_SOME(immutableName, identity::SemanticIdentifier::fromSource(tree.ident(ast::IdentId(
                                      tree.node(lhs).payload.words[ast::kIdentExprNameWord])))) {
          zc::Vector<checked::CheckerDisplayArgument> arguments;
          arguments.add(checked::CheckerDisplayArgument(
              checked::IdentifierDisplayArg{zc::mv(immutableName)}));
          if (!collect(makeFailure(extra.assignment, zc::mv(writeSpan),
                                   checked::CheckerErrorId::CannotMutateImmutableVariable(),
                                   zc::mv(arguments), zc::Vector<checked::CheckerNoteRef>(),
                                   ownerPreorder))) {
            return zc::none;
          }
        }
      }
    }
  }
  for (const auto& uninit : registry.diamondUninitReads) {
    ZC_IF_SOME(ownerPreorder, definitionPreorder(boundModule, uninit.owner)) {
      ZC_IF_SOME(readSpan, parsedModule.spanFor(tree.node(uninit.read).range)) {
        ZC_IF_SOME(bindingSpan, parsedModule.spanFor(tree.node(uninit.bindingName).range)) {
          zc::Vector<checked::CheckerNoteRef> notes;
          zc::Vector<checked::CheckerDisplayArgument> noArguments;
          zc::Maybe<identity::DefId> noCause;
          notes.add(checked::CheckerNoteRef{checked::CheckerNoteId::PlaceBecameUnavailableHere(),
                                            zc::mv(bindingSpan), zc::mv(noArguments),
                                            zc::mv(noCause)});
          if (!collect(makeFailure(
                  uninit.read, zc::mv(readSpan), checked::CheckerErrorId::UninitializedPlaceUse(),
                  zc::Vector<checked::CheckerDisplayArgument>(), zc::mv(notes), ownerPreorder))) {
            return zc::none;
          }
        }
      }
    }
  }
  if (failures.empty()) { return zc::none; }
  return zc::Maybe<BodyCheckingResult>(checked::CheckedFactsSourceRejected{
      zc::mv(failures), zc::Vector<checked::CheckerAdvisoryRef>(), zc::mv(ledgers)});
}

}  // namespace zomlang::compiler::checker::body::detail
