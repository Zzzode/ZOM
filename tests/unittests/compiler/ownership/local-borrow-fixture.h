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

#pragma once

#include "compiler/checker/body/body-checker.h"
#include "compiler/ownership/overlay/ownership-event-overlay.h"
#include "tests/unittests/compiler/mir/built-mir-test-access.h"
#include "tests/unittests/compiler/mir/mir-pipeline-fixture.h"

namespace zomlang::compiler::ownership::test {

/// Builds a local-borrow body through the public MIR and event-overlay verifiers.
/// Use a checked parameter reborrow to supply the reference result type and
/// semantic context. Replace its MIR body with a local borrow so derivation
/// tests can inspect an escaping local without publishing failed compilation.
class LocalBorrowFixture final {
public:
  explicit LocalBorrowFixture(mir::MirBorrowKind kind = mir::MirBorrowKind::Shared)
      : seed(kind == mir::MirBorrowKind::Shared
                 ? "fn entry(value: &i32) -> &i32 { return &*value; }"_zc
                 : "fn entry(value: &mut i32) -> &mut i32 { return &mut *value; }"_zc) {
    const auto& session = seed.sessionRef();
    auto overlayInput = session.getOwnershipEventOverlayInput(seed.builtMir().module());
    auto& input = ZC_REQUIRE_NONNULL(overlayInput);
    const mir::BuiltMirInput mirInput{input.hir, input.body, {}};
    auto built = mir::BuiltMirBuilder::build(mirInput);
    ZC_REQUIRE(built.isVerified());
    auto candidate = zc::mv(built).takeVerified();
    auto& functions = mir::BuiltMirTestAccess::functions(candidate);
    ZC_REQUIRE(functions.size() == 1 && functions[0].blocks.size() == 1);
    auto& function = functions[0];
    auto& statements = function.blocks[0].statements;
    ZC_REQUIRE(statements.size() == 2 &&
               statements[1].kind() == mir::MirStatementKind::BorrowCreation);
    const auto& borrow = statements[1].borrowCreationValue();
    auto& local = function.locals[0];
    local.kind = mir::MirLocalKind::UserLocal;
    local.type = borrow.source.resultType();
    const auto localPlace = [&] {
      return mir::MirPlace(local.id, local.type, zc::Vector<mir::MirProjection>{}, local.type);
    };
    const auto span = statements[1].sourceSpan();
    auto zero = checker::checked::CanonicalConstValue::integer(checker::signature::CanonicalInteger{
        checker::signature::IntegerSign::NonNegative, zc::Array<uint8_t>{}});
    zc::Vector<mir::MirStatement> localStatements;
    localStatements.add(mir::MirStatement::storageLive(local.id, local.sourceSpan));
    localStatements.add(mir::MirStatement::assign(
        localPlace(), mir::MirRvalue::use(mir::MirOperand::constant(local.type, zc::mv(zero))),
        mir::MirInitializationKind::Initialize, local.sourceSpan));
    localStatements.add(zc::mv(statements[0]));
    localStatements.add(
        mir::MirStatement::borrowCreation(borrow.destination.clone(), kind, localPlace(), span));
    statements = zc::mv(localStatements);

    auto encoded = seed.builtMir().encodeFunctionRecord(function, input.body.semanticTypes);
    auto expanded =
        ZC_REQUIRE_NONNULL(input.body.identities.module(input.hir.module())).key().encode();
    auto revision = mir::MirRevisionCodec::computeBuilt(
        input.hir.contextFingerprint(), expanded.asPtr(), input.hir.checkedFactsRevision(),
        input.hir.dispatchFactsRevision(), input.hir.borrowEvidenceRevision(),
        zc::arrayPtr(&ZC_REQUIRE_NONNULL(encoded), 1), zc::ArrayPtr<const zc::Array<uint8_t>>());
    mir::BuiltMirTestAccess::setRevision(candidate, ZC_REQUIRE_NONNULL(revision));
    auto verified = mir::BuiltMirVerifier::verify(zc::mv(candidate), mirInput);
    ZC_REQUIRE(verified.isVerified());
    builtValue.emplace(zc::mv(verified).takeVerified());

    EventOverlayInput localInput{input.admitted, input.checked, input.hir,
                                 ZC_REQUIRE_NONNULL(builtValue), zc::mv(input.body)};
    auto projected = EventOverlayBuilder::build(localInput);
    ZC_REQUIRE(projected.isVerified());
    auto verifiedOverlay =
        EventOverlayVerifier::verify(zc::mv(projected).takeVerified(), localInput);
    ZC_REQUIRE(verifiedOverlay.isVerified());
    overlayValue.emplace(zc::mv(verifiedOverlay).takeVerified());
  }

  const mir::VerifiedBuiltMir& builtMir() const { return ZC_REQUIRE_NONNULL(builtValue); }
  const VerifiedOwnershipEventOverlay& overlay() const { return ZC_REQUIRE_NONNULL(overlayValue); }

  const type::SemanticTypeStore& types() const {
    return ZC_REQUIRE_NONNULL(seed.sessionRef().getSemanticTypeStore());
  }

  interface::borrow_evidence::VerifiedBorrowEvidence cloneBorrowEvidence() const {
    auto repository = seed.sessionRef().getBorrowEvidenceRepository();
    auto result =
        ZC_REQUIRE_NONNULL(repository).capability().lookup(builtMir().borrowEvidenceLease());
    ZC_REQUIRE(result.isResolved());
    return result.evidence().clone();
  }

private:
  mir::MirPipelineFixture seed;
  zc::Maybe<mir::VerifiedBuiltMir> builtValue;
  zc::Maybe<VerifiedOwnershipEventOverlay> overlayValue;
};

}  // namespace zomlang::compiler::ownership::test
