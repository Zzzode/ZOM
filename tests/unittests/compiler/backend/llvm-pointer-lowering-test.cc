// Copyright (c) 2026 Zode.Z. All rights reserved
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

// Phase F4 backend contract: safe-reference PointerAttributes lower to LLVM
// nonnull/align/dereferenceable on parameters and returns; pointer ordering
// lowers to unsigned icmp predicates; multi-level dereference, linked lists,
// alias-safe rebuild, and overwrite ordering link and execute against a C
// fixture on the host at O0 and O2. Four-target IR and object emission is
// asserted without linking.

#include <cstdlib>
#include <string>
#if !defined(_WIN32)
#include <unistd.h>
#endif

#include "compiler/backend/llvm/llvm-translator.h"
#include "compiler/lir/lir-module.h"
#include "compiler/lir/verify/lir-verifier.h"
#include "compiler/target/target-registry.h"
#include "tests/unittests/compiler/test-semantic-identities.h"
#include "zc/ztest/test.h"

#if defined(ZOM_ABI_FIXTURE_CC)
#include "zc/core/filesystem.h"
#include "zc/core/subprocess.h"
#endif

namespace zomlang::compiler::backend::llvm {
namespace {

template <typename Name>
Name targetName(zc::StringPtr text) {
  auto name = Name::fromCanonical(text);
  return zc::mv(ZC_REQUIRE_NONNULL(name));
}

struct TestTarget final {
  zc::StringPtr architecture;
  zc::StringPtr vendor;
  zc::StringPtr os;
  zc::StringPtr environment;
  zc::StringPtr triple;
  zc::StringPtr layout;
  zc::StringPtr cpu;
  target::ObjectFormat format;
};

constexpr TestTarget x86Elf{
    "x86_64"_zc,
    "unknown"_zc,
    "linux"_zc,
    "gnu"_zc,
    "x86_64-unknown-linux-gnu"_zc,
    "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"_zc,
    "x86-64"_zc,
    target::ObjectFormat::Elf};
constexpr TestTarget x86Mach{
    "x86_64"_zc,
    "apple"_zc,
    "darwin"_zc,
    "unknown"_zc,
    "x86_64-apple-darwin"_zc,
    "e-m:o-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"_zc,
    "x86-64"_zc,
    target::ObjectFormat::MachO};
constexpr TestTarget armElf{
    "aarch64"_zc,
    "unknown"_zc,
    "linux"_zc,
    "gnu"_zc,
    "aarch64-unknown-linux-gnu"_zc,
    "e-m:e-p270:32:32-p271:32:32-p272:64:64-i8:8:32-i16:16:32-i64:64-i128:128-n32:64-S128-Fn32"_zc,
    "generic"_zc,
    target::ObjectFormat::Elf};
constexpr TestTarget armMach{
    "aarch64"_zc,
    "apple"_zc,
    "darwin"_zc,
    "unknown"_zc,
    "aarch64-apple-darwin"_zc,
    "e-m:o-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-n32:64-S128-Fn32"_zc,
    "apple-m1"_zc,
    target::ObjectFormat::MachO};

target::VerifiedTargetSelection verifiedTarget(const TestTarget& target) {
  using identity::TargetComponentName;
  auto semanticFeatures = identity::SortedTargetFeatureSet::from({});
  auto projection = identity::CanonicalTargetSpecificationKey::from(
      targetName<TargetComponentName>(target.architecture),
      targetName<TargetComponentName>(target.vendor), targetName<TargetComponentName>(target.os),
      targetName<TargetComponentName>(target.environment),
      targetName<TargetComponentName>("zom"_zc), 64, identity::Endianness::Little,
      zc::mv(ZC_REQUIRE_NONNULL(semanticFeatures)));
  auto spec =
      target::CanonicalTargetSpec::from(target.triple, target.layout, target.cpu, {}, "zom"_zc,
                                        target::BackendPanicStrategy::Abort, target.format);
  zc::Vector<target::CanonicalTargetSpec> specs;
  specs.add(zc::mv(ZC_REQUIRE_NONNULL(spec)));
  auto host = target::RegisteredTargetProfileName::from("host"_zc);
  auto profile = target::RegisteredTargetProfileRecord::from(
      ZC_REQUIRE_NONNULL(host).clone(), zc::mv(ZC_REQUIRE_NONNULL(projection)), {}, zc::mv(specs));
  zc::Vector<target::RegisteredTargetProfileRecord> profiles;
  profiles.add(zc::mv(ZC_REQUIRE_NONNULL(profile)));
  auto registry =
      target::TargetRegistrySnapshot::from(zc::mv(ZC_REQUIRE_NONNULL(host)), zc::mv(profiles));
  auto service = ZC_REQUIRE_NONNULL(registry).packageTargetService();
  auto selected = ZC_REQUIRE_NONNULL(service).select(zc::none, target::PackagePanicStrategy::Abort);
  auto verified = ZC_REQUIRE_NONNULL(registry).verify(ZC_REQUIRE_NONNULL(selected));
  ZC_REQUIRE(verified.is<target::VerifiedTargetSelection>());
  return zc::mv(verified).get<target::VerifiedTargetSelection>();
}

LlvmTranslationResult translateModule(const lir::Module& module, const TestTarget& target,
                                      OptLevel level = OptLevel::O0) {
  return LlvmTranslator().translate(module, verifiedTarget(target), level);
}

lir::ValueType i32() {
  return ZC_REQUIRE_NONNULL(lir::ValueType::integer(lir::IntegerBitWidth::Bit32));
}
lir::ValueType i1() {
  return ZC_REQUIRE_NONNULL(lir::ValueType::integer(lir::IntegerBitWidth::Bit1));
}
lir::ValueType i8() {
  return ZC_REQUIRE_NONNULL(lir::ValueType::integer(lir::IntegerBitWidth::Bit8));
}
lir::ValueType ptr() { return lir::ValueType::pointer(0); }

lir::Operand intConst(lir::ValueType carrier, uint64_t bits) {
  return lir::Operand::constant(ZC_REQUIRE_NONNULL(lir::IntegerConstant::from(carrier, bits)));
}

lir::Operand nullConst() {
  return lir::Operand::constant(ZC_REQUIRE_NONNULL(lir::NullPointerConstant::from(ptr())));
}

lir::LirBlockId block(uint32_t ordinal) {
  return ZC_REQUIRE_NONNULL(lir::LirBlockId::fromOrdinal(ordinal));
}

lir::PointerAttributes refAttrs(uint32_t size) {
  return lir::PointerAttributes{true, size == 0 ? 1 : size, size};
}

// Builds the F4 pointer module. All functions use explicit dense slots.
lir::Module buildPointerModule() {
  lir::AggregateTypeTable types;
  const auto word = i32();
  const auto boolean = i1();
  const auto pointer = ptr();

  zc::Vector<lir::AggregateField> nodeFields;
  nodeFields.add(lir::AggregateField(zc::str("value"), word));
  nodeFields.add(lir::AggregateField(zc::str("next"), pointer));
  const auto nodeCarrier = ZC_REQUIRE_NONNULL(types.intern(zc::mv(nodeFields)));

  zc::Vector<lir::AggregateField> pairFields;
  pairFields.add(lir::AggregateField(zc::str("x"), word));
  pairFields.add(lir::AggregateField(zc::str("y"), word));
  const auto pairCarrier = ZC_REQUIRE_NONNULL(types.intern(zc::mv(pairFields)));

  zc::Vector<lir::AggregateField> byteFields;
  byteFields.add(lir::AggregateField(zc::str("byte"), i8()));
  const auto byteCarrier = ZC_REQUIRE_NONNULL(types.intern(zc::mv(byteFields)));

  zc::Vector<lir::Function> functions;

  auto oneBlock = [&](zc::String&& name, lir::ValueType result, zc::Vector<lir::Local>&& parameters,
                      zc::Vector<lir::Local>&& locals, zc::Vector<lir::Statement>&& statements,
                      lir::Terminator terminator, lir::PointerAttributes returnAttributes = {}) {
    zc::Vector<lir::BasicBlock> blocks;
    blocks.add(lir::BasicBlock(block(1), zc::mv(statements), zc::mv(terminator)));
    functions.add(lir::Function(tests::testDefinition(static_cast<uint32_t>(functions.size())),
                                zc::mv(name), result, zc::mv(parameters), zc::mv(locals),
                                zc::mv(blocks), returnAttributes));
  };

  // 1. Safe-reference read with parameter attributes.
  {
    zc::Vector<lir::Local> parameters;
    parameters.add(lir::Local(1, pointer, refAttrs(4)));
    zc::Vector<lir::Local> locals;
    locals.add(lir::Local(2, word));
    zc::Vector<lir::Statement> statements;
    statements.add(lir::Statement::loadField(2, 1, 0));
    oneBlock(zc::str("zom_f4_ref_get"), word, zc::mv(parameters), zc::mv(locals),
             zc::mv(statements), lir::Terminator::returnLocal(2));
  }
  // 2. Safe-reference write.
  {
    zc::Vector<lir::Local> parameters;
    parameters.add(lir::Local(1, pointer, refAttrs(4)));
    parameters.add(lir::Local(2, word));
    zc::Vector<lir::Statement> statements;
    statements.add(lir::Statement::storeField(1, lir::Operand::localUse(2), 0));
    oneBlock(zc::str("zom_f4_ref_set"), lir::ValueType::unit(), zc::mv(parameters), {},
             zc::mv(statements), lir::Terminator::returnVoid());
  }
  // 3. Safe-reference identity with return attributes.
  {
    zc::Vector<lir::Local> parameters;
    parameters.add(lir::Local(1, pointer, refAttrs(4)));
    oneBlock(zc::str("zom_f4_ref_identity"), pointer, zc::mv(parameters), {}, {},
             lir::Terminator::returnLocal(1), refAttrs(4));
  }
  // 4. Raw-pointer read with empty attributes.
  {
    zc::Vector<lir::Local> parameters;
    parameters.add(lir::Local(1, pointer));
    zc::Vector<lir::Local> locals;
    locals.add(lir::Local(2, word));
    zc::Vector<lir::Statement> statements;
    statements.add(lir::Statement::loadField(2, 1, 0));
    oneBlock(zc::str("zom_f4_raw_get"), word, zc::mv(parameters), zc::mv(locals),
             zc::mv(statements), lir::Terminator::returnLocal(2));
  }
  // 5. Raw-pointer write.
  {
    zc::Vector<lir::Local> parameters;
    parameters.add(lir::Local(1, pointer));
    parameters.add(lir::Local(2, word));
    zc::Vector<lir::Statement> statements;
    statements.add(lir::Statement::storeField(1, lir::Operand::localUse(2), 0));
    oneBlock(zc::str("zom_f4_raw_set"), lir::ValueType::unit(), zc::mv(parameters), {},
             zc::mv(statements), lir::Terminator::returnVoid());
  }
  // 6. Two-level raw-pointer read.
  {
    zc::Vector<lir::Local> parameters;
    parameters.add(lir::Local(1, pointer));
    zc::Vector<lir::Local> locals;
    locals.add(lir::Local(2, pointer));
    locals.add(lir::Local(3, word));
    zc::Vector<lir::Statement> statements;
    statements.add(lir::Statement::loadField(2, 1, 0));
    statements.add(lir::Statement::loadField(3, 2, 0));
    oneBlock(zc::str("zom_f4_dbl_get"), word, zc::mv(parameters), zc::mv(locals),
             zc::mv(statements), lir::Terminator::returnLocal(3));
  }
  // 7. Two-level raw-pointer write.
  {
    zc::Vector<lir::Local> parameters;
    parameters.add(lir::Local(1, pointer));
    parameters.add(lir::Local(2, word));
    zc::Vector<lir::Local> locals;
    locals.add(lir::Local(3, pointer));
    zc::Vector<lir::Statement> statements;
    statements.add(lir::Statement::loadField(3, 1, 0));
    statements.add(lir::Statement::storeField(3, lir::Operand::localUse(2), 0));
    oneBlock(zc::str("zom_f4_dbl_set"), lir::ValueType::unit(), zc::mv(parameters), zc::mv(locals),
             zc::mv(statements), lir::Terminator::returnVoid());
  }
  // 8. Alias-safe pair swap: load both fields before storing.
  {
    zc::Vector<lir::Local> parameters;
    parameters.add(lir::Local(1, pointer));
    zc::Vector<lir::Local> locals;
    locals.add(lir::Local(2, word));
    locals.add(lir::Local(3, word));
    zc::Vector<lir::Statement> statements;
    statements.add(lir::Statement::loadField(2, 1, 0));
    statements.add(lir::Statement::loadField(3, 1, 4));
    statements.add(lir::Statement::storeField(1, lir::Operand::localUse(3), 0));
    statements.add(lir::Statement::storeField(1, lir::Operand::localUse(2), 4));
    oneBlock(zc::str("zom_f4_swap_pair"), lir::ValueType::unit(), zc::mv(parameters),
             zc::mv(locals), zc::mv(statements), lir::Terminator::returnVoid());
  }
  // 9. Null equality.
  {
    zc::Vector<lir::Local> parameters;
    parameters.add(lir::Local(1, pointer));
    zc::Vector<lir::Local> locals;
    locals.add(lir::Local(2, boolean));
    zc::Vector<lir::Statement> statements;
    statements.add(
        lir::Statement::compare(2, lir::ComparisonOp::Eq, lir::Operand::localUse(1), nullConst()));
    oneBlock(zc::str("zom_f4_is_null"), boolean, zc::mv(parameters), zc::mv(locals),
             zc::mv(statements), lir::Terminator::returnLocal(2));
  }
  // 10. Unsigned pointer greater-than null.
  {
    zc::Vector<lir::Local> parameters;
    parameters.add(lir::Local(1, pointer));
    zc::Vector<lir::Local> locals;
    locals.add(lir::Local(2, boolean));
    zc::Vector<lir::Statement> statements;
    statements.add(
        lir::Statement::compare(2, lir::ComparisonOp::UGt, lir::Operand::localUse(1), nullConst()));
    oneBlock(zc::str("zom_f4_ptr_gt_null"), boolean, zc::mv(parameters), zc::mv(locals),
             zc::mv(statements), lir::Terminator::returnLocal(2));
  }
  // 11. Zero-sized reference address from a private byte global.
  {
    zc::Vector<lir::Local> locals;
    locals.add(lir::Local(1, pointer));
    zc::Vector<lir::Statement> statements;
    statements.add(lir::Statement::globalAddr(1, 1));
    oneBlock(zc::str("zom_f4_zst_addr"), pointer, {}, zc::mv(locals), zc::mv(statements),
             lir::Terminator::returnLocal(1), lir::PointerAttributes{true, 1, 0});
  }
  // 12. Overwrite order: stage new value, call the recorder/destructor, write.
  {
    zc::Vector<lir::Local> parameters;
    parameters.add(lir::Local(1, pointer));
    parameters.add(lir::Local(2, word));
    zc::Vector<lir::Local> locals;
    locals.add(lir::Local(3, word));
    zc::Vector<lir::Statement> entry;
    entry.add(lir::Statement::assign(3, lir::Operand::localUse(2)));
    zc::Vector<lir::Operand> recordArgs;
    recordArgs.add(lir::Operand::localUse(1));
    auto recordCall = lir::Terminator::externCall(1, 0, zc::mv(recordArgs), block(2));
    ZC_REQUIRE(recordCall != zc::none);
    zc::Vector<lir::BasicBlock> blocks;
    blocks.add(lir::BasicBlock(block(1), zc::mv(entry), zc::mv(ZC_REQUIRE_NONNULL(recordCall))));
    zc::Vector<lir::Statement> write;
    write.add(lir::Statement::storeField(1, lir::Operand::localUse(3), 0));
    blocks.add(lir::BasicBlock(block(2), zc::mv(write), lir::Terminator::returnVoid()));
    functions.add(lir::Function(tests::testDefinition(11), zc::str("zom_f4_overwrite_order"),
                                lir::ValueType::unit(), zc::mv(parameters), zc::mv(locals),
                                zc::mv(blocks)));
  }
  // 13. Linked-list sum loop.
  {
    zc::Vector<lir::Local> parameters;
    parameters.add(lir::Local(1, pointer));
    zc::Vector<lir::Local> locals;
    locals.add(lir::Local(2, word));
    locals.add(lir::Local(3, pointer));
    locals.add(lir::Local(4, word));
    locals.add(lir::Local(5, pointer));
    locals.add(lir::Local(6, boolean));
    locals.add(lir::Local(7, word));
    zc::Vector<lir::BasicBlock> blocks;
    {
      zc::Vector<lir::Statement> stmts;
      stmts.add(lir::Statement::assign(2, intConst(word, 0)));
      stmts.add(lir::Statement::assign(3, lir::Operand::localUse(1)));
      blocks.add(lir::BasicBlock(block(1), zc::mv(stmts), lir::Terminator::gotoBlock(block(2))));
    }
    {
      zc::Vector<lir::Statement> stmts;
      stmts.add(lir::Statement::compare(6, lir::ComparisonOp::Ne, lir::Operand::localUse(3),
                                        nullConst()));
      blocks.add(lir::BasicBlock(block(2), zc::mv(stmts),
                                 lir::Terminator::condBranch(6, block(3), block(4))));
    }
    {
      zc::Vector<lir::Statement> stmts;
      stmts.add(lir::Statement::loadField(4, 3, 0));
      stmts.add(lir::Statement::loadField(5, 3, 8));
      stmts.add(lir::Statement::arithmetic(7, lir::ArithmeticOp::Add, lir::Operand::localUse(2),
                                           lir::Operand::localUse(4)));
      stmts.add(lir::Statement::assign(2, lir::Operand::localUse(7)));
      stmts.add(lir::Statement::assign(3, lir::Operand::localUse(5)));
      blocks.add(lir::BasicBlock(block(3), zc::mv(stmts), lir::Terminator::gotoBlock(block(2))));
    }
    blocks.add(
        lir::BasicBlock(block(4), zc::Vector<lir::Statement>(), lir::Terminator::returnLocal(2)));
    functions.add(lir::Function(tests::testDefinition(12), zc::str("zom_f4_list_sum"), word,
                                zc::mv(parameters), zc::mv(locals), zc::mv(blocks)));
  }
  // 14. Linked-list in-place doubling loop.
  {
    zc::Vector<lir::Local> parameters;
    parameters.add(lir::Local(1, pointer));
    zc::Vector<lir::Local> locals;
    locals.add(lir::Local(2, pointer));
    locals.add(lir::Local(3, word));
    locals.add(lir::Local(4, word));
    locals.add(lir::Local(5, pointer));
    locals.add(lir::Local(6, boolean));
    zc::Vector<lir::BasicBlock> blocks;
    {
      zc::Vector<lir::Statement> stmts;
      stmts.add(lir::Statement::assign(2, lir::Operand::localUse(1)));
      blocks.add(lir::BasicBlock(block(1), zc::mv(stmts), lir::Terminator::gotoBlock(block(2))));
    }
    {
      zc::Vector<lir::Statement> stmts;
      stmts.add(lir::Statement::compare(6, lir::ComparisonOp::Ne, lir::Operand::localUse(2),
                                        nullConst()));
      blocks.add(lir::BasicBlock(block(2), zc::mv(stmts),
                                 lir::Terminator::condBranch(6, block(3), block(4))));
    }
    {
      zc::Vector<lir::Statement> stmts;
      stmts.add(lir::Statement::loadField(3, 2, 0));
      stmts.add(lir::Statement::arithmetic(4, lir::ArithmeticOp::Mul, lir::Operand::localUse(3),
                                           intConst(word, 2)));
      stmts.add(lir::Statement::storeField(2, lir::Operand::localUse(4), 0));
      stmts.add(lir::Statement::loadField(5, 2, 8));
      stmts.add(lir::Statement::assign(2, lir::Operand::localUse(5)));
      blocks.add(lir::BasicBlock(block(3), zc::mv(stmts), lir::Terminator::gotoBlock(block(2))));
    }
    blocks.add(
        lir::BasicBlock(block(4), zc::Vector<lir::Statement>(), lir::Terminator::returnVoid()));
    functions.add(lir::Function(tests::testDefinition(13), zc::str("zom_f4_list_double"),
                                lir::ValueType::unit(), zc::mv(parameters), zc::mv(locals),
                                zc::mv(blocks)));
  }

  // One byte global backing the ZST address.
  zc::Vector<lir::Operand> byteMembers;
  byteMembers.add(intConst(i8(), 0));
  auto byteConstant = lir::AggregateConstant::from(types, byteCarrier, zc::mv(byteMembers));
  ZC_REQUIRE(byteConstant != zc::none);
  zc::Vector<lir::GlobalData> globals;
  globals.add(lir::GlobalData(1, lir::Operand::constant(zc::mv(ZC_REQUIRE_NONNULL(byteConstant))),
                              zc::str("zom.internal.global.1")));

  // The C recorder/destructor invoked by the overwrite-order function.
  zc::Vector<lir::ValueType> recordParameters;
  recordParameters.add(pointer);
  zc::Vector<lir::ExternalSymbol> externals;
  externals.add(lir::ExternalSymbol(lir::ExternalSymbolKind::C, zc::str("zom_f4_record_drop"),
                                    lir::ValueType::unit(), zc::mv(recordParameters)));

  // nodeCarrier/pairCarrier are referenced only to keep the layout table alive
  // and document the ABI offsets used above.
  (void)nodeCarrier;
  (void)pairCarrier;
  return lir::Module(zc::mv(types), zc::mv(functions), {}, zc::mv(globals), zc::mv(externals));
}

ZC_TEST("LLVM emits pointer attributes and unsigned compares on all four targets") {
  auto module = buildPointerModule();
  ZC_REQUIRE(lir::LirStructuralVerifier::verify(module) == zc::none);
  for (const auto& target : {x86Elf, x86Mach, armElf, armMach}) {
    auto result = translateModule(module, target);
    ZC_REQUIRE(result.verified(), result.diagnostic());
    ZC_EXPECT(result.objectCode().size() != 0);
    const auto ir = result.textualIr();
    ZC_EXPECT(ir.contains("@zom_f4_ref_get("_zc));
    ZC_EXPECT(ir.contains("@zom_f4_ref_identity("_zc));
    ZC_EXPECT(ir.contains("@zom_f4_zst_addr("_zc));
    ZC_EXPECT(ir.contains("@zom_f4_list_sum("_zc));
    ZC_EXPECT(ir.contains("nonnull"_zc));
    ZC_EXPECT(ir.contains("dereferenceable(4)"_zc));
    ZC_EXPECT(ir.contains("align 4"_zc));
    ZC_EXPECT(ir.contains("icmp ugt"_zc));
    ZC_EXPECT(ir.contains("icmp ne"_zc));
    // The zero-sized reference carries align 1 and no dereferenceable range.
    // Return attributes are printed before the function name on the define line.
    const std::string irText(ir.cStr());
    const auto lineOf = [&](const std::string& symbol) {
      const auto at = irText.find(symbol);
      ZC_REQUIRE(at != std::string::npos);
      const auto start = irText.rfind('\n', at) + 1;
      const auto end = irText.find('\n', at);
      return irText.substr(start, end == std::string::npos ? std::string::npos : end - start);
    };
    const std::string zstLine = lineOf("@zom_f4_zst_addr(");
    ZC_EXPECT(zstLine.find("nonnull") != std::string::npos, zstLine.c_str());
    ZC_EXPECT(zstLine.find("align 1") != std::string::npos, zstLine.c_str());
    ZC_EXPECT(zstLine.find("dereferenceable") == std::string::npos, zstLine.c_str());
    const std::string identityLine = lineOf("@zom_f4_ref_identity(");
    ZC_EXPECT(identityLine.find("dereferenceable(4)") != std::string::npos, identityLine.c_str());
    // Raw-pointer parameters stay attribute-free.
    const std::string rawGetLine = lineOf("@zom_f4_raw_get(");
    ZC_EXPECT(rawGetLine.find("nonnull") == std::string::npos, rawGetLine.c_str());
    ZC_EXPECT(rawGetLine.find("align") == std::string::npos, rawGetLine.c_str());
    ZC_EXPECT(rawGetLine.find("dereferenceable") == std::string::npos, rawGetLine.c_str());
    // ExternalSymbol C declarations never receive safe-reference attributes.
    std::string recordDeclLine;
    size_t searchFrom = 0;
    while (true) {
      const auto nl = irText.find('\n', searchFrom);
      const std::string line =
          irText.substr(searchFrom, nl == std::string::npos ? std::string::npos : nl - searchFrom);
      if (line.find("declare") != std::string::npos &&
          line.find("@zom_f4_record_drop(") != std::string::npos) {
        recordDeclLine = line;
        break;
      }
      if (nl == std::string::npos) break;
      searchFrom = nl + 1;
    }
    ZC_EXPECT(!recordDeclLine.empty(), irText.c_str());
    ZC_EXPECT(recordDeclLine.find("nonnull") == std::string::npos, recordDeclLine.c_str());
    ZC_EXPECT(recordDeclLine.find("align") == std::string::npos, recordDeclLine.c_str());
    ZC_EXPECT(recordDeclLine.find("dereferenceable") == std::string::npos, recordDeclLine.c_str());
    // The conservative contract never emits noalias.
    ZC_EXPECT(irText.find("noalias") == std::string::npos);
  }
}

// A signed ordering compare on pointer carriers is rejected at the translation
// boundary. The structural verifier runs first inside translate() and rejects
// the closed matrix violation; the translator's own pointer-predicate guard is
// defense in depth behind that same check.
ZC_TEST("LLVM translation rejects a signed ordering compare on pointer operands") {
  const auto pointerCarrier = ptr();
  const auto boolean = i1();
  zc::Vector<lir::Local> parameters;
  parameters.add(lir::Local(1, pointerCarrier));
  parameters.add(lir::Local(2, pointerCarrier));
  zc::Vector<lir::Local> locals;
  locals.add(lir::Local(3, boolean));
  zc::Vector<lir::Statement> statements;
  statements.add(lir::Statement::compare(3, lir::ComparisonOp::Lt, lir::Operand::localUse(1),
                                         lir::Operand::localUse(2)));
  zc::Vector<lir::BasicBlock> blocks;
  blocks.add(lir::BasicBlock(block(1), zc::mv(statements), lir::Terminator::returnLocal(3)));
  zc::Vector<lir::Function> functions;
  functions.add(lir::Function(tests::testDefinition(0), zc::str("zom_f4_bad_signed_ptr_cmp"),
                              boolean, zc::mv(parameters), zc::mv(locals), zc::mv(blocks)));
  lir::Module module(zc::mv(functions));
  auto result = translateModule(module, x86Mach);
  ZC_EXPECT(!result.verified());
}

#if defined(ZOM_ABI_FIXTURE_CC) && defined(ZOM_POINTER_FIXTURE_SOURCE)
#if defined(__x86_64__) && defined(__APPLE__)
constexpr auto& nativePointerTarget = x86Mach;
#elif defined(__x86_64__)
constexpr auto& nativePointerTarget = x86Elf;
#elif defined(__APPLE__)
constexpr auto& nativePointerTarget = armMach;
#else
constexpr auto& nativePointerTarget = armElf;
#endif

ZC_TEST("Pointer lowering links and executes the C interop fixture at O0 and O2") {
  auto module = buildPointerModule();
  auto disk = zc::newDiskFilesystem();
  char scratch[] = "/tmp/zom-llvm-f4-XXXXXX";
  ZC_REQUIRE(mkdtemp(scratch) != nullptr);
  const auto path = zc::Path::parse(zc::StringPtr(scratch).slice(1));
  ZC_DEFER((void)disk->getRoot().tryRemove(path));
  auto directory = disk->getRoot().openSubdir(path, zc::WriteMode::MODIFY);

  for (const auto level : {OptLevel::O0, OptLevel::O2}) {
    auto result = translateModule(module, nativePointerTarget, level);
    ZC_REQUIRE(result.verified(), result.diagnostic());
    directory->openFile(zc::Path::parse("zom.o"_zc), zc::WriteMode::CREATE | zc::WriteMode::MODIFY)
        ->writeAll(result.objectCode());
    auto link = zc::SubprocessCommand(ZOM_ABI_FIXTURE_CC)
                    .cwd(scratch)
                    .arg(ZOM_POINTER_FIXTURE_SOURCE)
                    .arg("zom.o"_zc)
                    .arg("-o"_zc)
                    .arg("call"_zc)
                    .run();
    ZC_REQUIRE(link.spawned(), link.spawnErrno());
    ZC_REQUIRE(link.output().succeeded(), link.output().capturedStderr.asChars());
    auto execution = zc::SubprocessCommand(zc::str(scratch, "/call")).run();
    ZC_REQUIRE(execution.spawned(), execution.spawnErrno());
    ZC_EXPECT(execution.output().succeeded(),
              zc::str("pointer fixture failed with code ", execution.output().code, ": ",
                      execution.output().capturedStderr.asChars()));
    ZC_REQUIRE(directory->tryRemove(zc::Path::parse("zom.o"_zc)));
  }
}
#endif

}  // namespace
}  // namespace zomlang::compiler::backend::llvm
