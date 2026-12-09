// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "tests/unittests/compiler/mir/mir-pipeline-fixture.h"

namespace zomlang::compiler::mir {
namespace {

ZC_TEST("Built MIR omits the join when both statement branches return") {
  const MirPipelineFixture fixture(R"zom(
fn choose(flag: bool, a: i32, b: i32) -> i32 {
  if (flag) {
    let doubled: i32 = a + a;
    return doubled;
  } else {
    return b + 2;
  }
}
)zom"_zc);
  const auto& function = fixture.builtMir().functions()[0];
  ZC_REQUIRE(function.blocks.size() == 3);
  ZC_EXPECT(function.blocks[0].terminator.kind() == MirTerminatorKind::SwitchInt);
  for (size_t index = 1; index < function.blocks.size(); ++index) {
    ZC_EXPECT(function.blocks[index].terminator.kind() == MirTerminatorKind::Return);
  }
}

zc::Vector<MirLocalId> deinitializedLocals(const MirBasicBlock& block) {
  zc::Vector<MirLocalId> locals;
  for (size_t index = 0; index < block.statements.size(); ++index) {
    const auto& statement = block.statements[index];
    if (statement.kind() != MirStatementKind::Deinitialize) continue;
    const auto local = statement.deinitializeValue().destination.local();
    ZC_REQUIRE(index + 1 < block.statements.size());
    const auto& dead = block.statements[index + 1];
    ZC_REQUIRE(dead.kind() == MirStatementKind::StorageDead);
    ZC_EXPECT(dead.storageLocal() == local);
    locals.add(local);
  }
  return locals;
}

ZC_TEST("Built MIR cleans lexical locals in reverse order before nested break and return") {
  const MirPipelineFixture fixture(R"zom(
fn exitNested(loop: bool, early: bool, value: i32) -> i32 {
  while (loop) {
    let outer: i32 = value + 2;
    if (early) {
      let inner: i32 = outer * 2;
      return inner;
    } else {
      let inner: i32 = outer + 3;
      if (inner > 0) {
        break;
      }
    }
    continue;
  }
  return value;
}
)zom"_zc);
  const auto& function = fixture.builtMir().functions()[0];
  unsigned cleanedBreak = 0;
  unsigned cleanedReturn = 0;
  for (const auto& block : function.blocks) {
    const auto locals = deinitializedLocals(block);
    if (locals.size() != 2) continue;
    ZC_EXPECT(locals[0].ordinal() > locals[1].ordinal());
    if (block.terminator.kind() == MirTerminatorKind::Goto) ++cleanedBreak;
    if (block.terminator.kind() == MirTerminatorKind::Return) ++cleanedReturn;
  }
  ZC_EXPECT(cleanedBreak == 1);
  ZC_EXPECT(cleanedReturn == 1);
}

ZC_TEST("Ownership accepts structured jumps across a for and do-while loop") {
  const MirPipelineFixture fixture(R"zom(
fn nested(skip: bool, stop: bool, base: i32) -> i32 {
  mut sum: i32 = base;
  outside: for (let index = 0; index < 5; index = index + 1) {
    do {
      if (skip) {
        continue outside;
      }
      if (stop) {
        break outside;
      }
      if (index < 2) {
        continue;
      }
      sum += index;
      if (sum > 8) {
        break;
      }
    } while (sum < 10);
  }
  return sum;
}
)zom"_zc);
  const auto& function = fixture.builtMir().functions()[0];
  for (const auto& block : function.blocks) {
    ZC_EXPECT(block.terminator.kind() != MirTerminatorKind::Unreachable);
  }
  const auto& session = fixture.sessionRef();
  ZC_EXPECT(session.getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session.getVerifiedExecutableMirModules().size() == 1);
}

ZC_TEST("Ownership joins late initialization by intersecting predecessor states") {
  const MirPipelineFixture initialized(R"zom(
fn assigned(first: bool, second: bool, base: i32) -> i32 {
  mut value: i32;
  if (first) {
    value = base + 1;
  } else if (second) {
    value = base + 2;
  } else {
    value = base + 3;
  }
  return value;
}
)zom"_zc);
  ZC_EXPECT(initialized.sessionRef().getOwnershipCheckedMirModules().size() == 1);

  MirPipelineProbe uninitialized(R"zom(
fn missing(first: bool, second: bool) -> i32 {
  mut value: i32;
  if (first) {
    value = 1;
  } else if (second) {
    value = 2;
  }
  return value;
}
)zom"_zc);
  ZC_EXPECT(uninitialized.bound());
  ZC_EXPECT(!uninitialized.checked());
  ZC_EXPECT(uninitialized.hasOnlyDiagnostic(diagnostics::DiagID::UninitializedPlaceUse));
  ZC_EXPECT(uninitialized.incidentCount() == 0);
  ZC_EXPECT(uninitialized.mirModuleCount() == 0);
}

ZC_TEST("An unconditional loop reaches its exit only through the initializing break") {
  const MirPipelineFixture fixture(R"zom(
fn breakout(base: i32) -> i32 {
  mut value: i32;
  while (true) {
    let adjusted: i32 = base + 1;
    value = adjusted * 2;
    break;
  }
  return value;
}
)zom"_zc);
  const auto& function = fixture.builtMir().functions()[0];
  for (const auto& block : function.blocks) {
    ZC_EXPECT(block.terminator.kind() != MirTerminatorKind::SwitchInt);
  }
}

ZC_TEST("Recursive HIR fails closed on an unsupported expression inside a branch") {
  MirPipelineProbe unsupported(R"zom(
fn castInBranch(flag: bool, value: i32) -> i64 {
  if (flag) {
    return value as i64;
  }
  return 0;
}
)zom"_zc);
  ZC_EXPECT(unsupported.bound());
  ZC_EXPECT(!unsupported.checked());
  ZC_EXPECT(unsupported.hasOnlyDiagnostic(diagnostics::DiagID::FunctionBodySemanticsUnavailable));
  ZC_EXPECT(unsupported.incidentCount() == 0);
  ZC_EXPECT(unsupported.mirModuleCount() == 0);
}

}  // namespace
}  // namespace zomlang::compiler::mir
