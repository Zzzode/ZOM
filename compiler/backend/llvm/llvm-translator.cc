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

#include "compiler/backend/llvm/llvm-translator.h"

#include "compiler/backend/llvm/llvm-c-abi-internal.h"
#include "compiler/lir/verify/lir-verifier.h"
#include "compiler/target/target-registry.h"
#include "zc/core/map.h"

// LLVM headers are confined to the backend_llvm target: this translation unit
// and llvm-c-abi.cc (through llvm-abi-support.hpp) are the only sources that
// see LLVM declarations, and no public or frontend header exposes an LLVM type.
// std:: is used here because these are the LLVM ABI types (std::string,
// std::unique_ptr, llvm::raw_string_ostream); they never escape into a ZOM
// header.
#include <llvm/ADT/SmallVector.h>                // IWYU pragma: keep
#include <llvm/IR/Attributes.h>                  // IWYU pragma: keep
#include <llvm/IR/BasicBlock.h>                  // IWYU pragma: keep
#include <llvm/IR/Constants.h>                   // IWYU pragma: keep
#include <llvm/IR/DataLayout.h>                  // IWYU pragma: keep
#include <llvm/IR/DerivedTypes.h>                // IWYU pragma: keep
#include <llvm/IR/Function.h>                    // IWYU pragma: keep
#include <llvm/IR/GlobalValue.h>                 // IWYU pragma: keep
#include <llvm/IR/IRBuilder.h>                   // IWYU pragma: keep
#include <llvm/IR/Instructions.h>                // IWYU pragma: keep
#include <llvm/IR/LLVMContext.h>                 // IWYU pragma: keep
#include <llvm/IR/LegacyPassManager.h>           // IWYU pragma: keep
#include <llvm/IR/Module.h>                      // IWYU pragma: keep
#include <llvm/IR/Type.h>                        // IWYU pragma: keep
#include <llvm/IR/Verifier.h>                    // IWYU pragma: keep
#include <llvm/MC/TargetRegistry.h>              // IWYU pragma: keep
#include <llvm/Passes/PassBuilder.h>             // IWYU pragma: keep
#include <llvm/Support/CodeGen.h>                // IWYU pragma: keep
#include <llvm/Support/TargetSelect.h>           // IWYU pragma: keep
#include <llvm/Support/raw_ostream.h>            // IWYU pragma: keep
#include <llvm/Target/TargetMachine.h>           // IWYU pragma: keep
#include <llvm/Target/TargetOptions.h>           // IWYU pragma: keep
#include <llvm/TargetParser/SubtargetFeature.h>  // IWYU pragma: keep
#include <llvm/TargetParser/Triple.h>            // IWYU pragma: keep
#include <llvm/Transforms/Utils/Mem2Reg.h>       // IWYU pragma: keep

#include <memory>
#include <optional>
#include <string>

namespace zomlang::compiler::backend::llvm {
namespace {

/// \brief Maps a closed LIR integer width to its bit count for LLVM iN types.
uint32_t bitCountFor(lir::IntegerBitWidth width) noexcept { return static_cast<uint32_t>(width); }

int compareRuntimeSymbolNames(zc::StringPtr left, zc::StringPtr right) noexcept {
  const size_t shared = left.size() < right.size() ? left.size() : right.size();
  for (size_t index = 0; index < shared; ++index) {
    const auto leftByte = static_cast<uint8_t>(left[index]);
    const auto rightByte = static_cast<uint8_t>(right[index]);
    if (leftByte != rightByte) return leftByte < rightByte ? -1 : 1;
  }
  if (left.size() == right.size()) return 0;
  return left.size() < right.size() ? -1 : 1;
}

/// \brief Maps one LIR integer width to its LLVM iN type.
::llvm::IntegerType* integerType(::llvm::LLVMContext& context,
                                 lir::IntegerBitWidth width) noexcept {
  return ::llvm::Type::getIntNTy(context, bitCountFor(width));
}

/// \brief Applies the verified safe-reference attributes to one LLVM argument.
///
/// Only non-empty PointerAttributes are emitted; raw pointers and other
/// carriers have empty attributes and stay untouched. `noalias` is never emitted
/// because unsafe code may hold an aliasing raw pointer alongside the
/// reference.
void applyParameterAttributes(::llvm::LLVMContext& context, ::llvm::Argument* argument,
                              const lir::PointerAttributes& attributes) {
  if (attributes.empty()) return;
  if (attributes.nonNull) {
    argument->addAttr(::llvm::Attribute::get(context, ::llvm::Attribute::NonNull));
  }
  if (attributes.alignBytes != 0) {
    argument->addAttr(::llvm::Attribute::getWithAlignment(
        context, ::llvm::Align(static_cast<uint64_t>(attributes.alignBytes))));
  }
  if (attributes.dereferenceableBytes > 0) {
    argument->addAttr(::llvm::Attribute::getWithDereferenceableBytes(
        context, static_cast<uint64_t>(attributes.dereferenceableBytes)));
  }
}

/// \brief Applies the verified safe-reference attributes to a function result.
void applyReturnAttributes(::llvm::LLVMContext& context, ::llvm::Function* function,
                           const lir::PointerAttributes& attributes) {
  if (attributes.empty()) return;
  if (attributes.nonNull) {
    function->addRetAttr(::llvm::Attribute::get(context, ::llvm::Attribute::NonNull));
  }
  if (attributes.alignBytes != 0) {
    function->addRetAttr(::llvm::Attribute::getWithAlignment(
        context, ::llvm::Align(static_cast<uint64_t>(attributes.alignBytes))));
  }
  if (attributes.dereferenceableBytes > 0) {
    function->addRetAttr(::llvm::Attribute::getWithDereferenceableBytes(
        context, static_cast<uint64_t>(attributes.dereferenceableBytes)));
  }
}

// Unit maps to LLVM void and is only representable as a function result.
// Aggregate layouts can share nested layouts, so validate each once.
bool isStorable(const lir::AggregateTypeTable& types, lir::ValueType type,
                zc::HashSet<lir::ValueType>& checked) {
  if (type.kind() == lir::ValueTypeKind::Unit) return false;
  if (type.kind() != lir::ValueTypeKind::Aggregate || checked.contains(type)) return true;
  for (const auto& field : types.fields(type)) {
    if (!isStorable(types, field.type, checked)) return false;
  }
  checked.insert(type);
  return true;
}

// Check module ownership and LLVM type admission before constructing types.
zc::Maybe<zc::StringPtr> llvmCarrierFailure(const lir::Module& module) {
  const auto& types = module.aggregateTypes();
  zc::HashSet<lir::ValueType> checkedLayouts;
  zc::StringPtr failure;
  const auto validCarrier = [&](lir::ValueType type, bool result = false) {
    if (!types.contains(type)) {
      failure = "LIR aggregate carrier does not name a layout in this module"_zc;
      return false;
    }
    if (type.kind() == lir::ValueTypeKind::Unit && result) return true;
    if (!isStorable(types, type, checkedLayouts)) {
      failure = "LIR unit carrier cannot occupy an LLVM parameter, field, or local"_zc;
      return false;
    }
    return true;
  };
  const auto validOperand = [&](const lir::Operand& operand) {
    return !operand.isAggregateConstant() || validCarrier(operand.constantCarrier());
  };
  const auto validSignature = [&](lir::ValueType result,
                                  zc::ArrayPtr<const lir::ValueType> parameters) {
    if (!validCarrier(result, true)) return false;
    for (const auto parameter : parameters) {
      if (!validCarrier(parameter)) return false;
    }
    return true;
  };
  const auto validArguments = [&](const lir::Terminator& terminator) {
    for (const auto& operand : terminator.callArguments()) {
      if (!validOperand(operand)) return false;
    }
    return true;
  };

  for (const auto& global : module.globals()) {
    if (!global.value().isConstant()) return "LIR global must hold a constant value"_zc;
    if (!validCarrier(global.value().constantCarrier())) return failure;
  }
  for (const auto& global : module.externalGlobals()) {
    if (global.carrier().kind() == lir::ValueTypeKind::Unit || !validCarrier(global.carrier())) {
      return failure;
    }
  }
  for (const auto& symbol : module.externalSymbols()) {
    if (!validSignature(symbol.returnCarrier(), symbol.parameterCarriers())) return failure;
  }
  for (const auto& function : module.functions()) {
    if (!validCarrier(function.returnCarrier(), true)) return failure;
    for (const auto& parameter : function.parameters()) {
      if (!validCarrier(parameter.carrier())) return failure;
    }
    for (const auto& local : function.locals()) {
      if (!validCarrier(local.carrier())) return failure;
    }
    for (const auto& block : function.blocks()) {
      for (const auto& statement : block.statements()) {
        if (!validOperand(statement.left()) || !validOperand(statement.right())) return failure;
      }
      const auto& term = block.terminator();
      switch (term.kind()) {
        case lir::TerminatorKind::Call:
        case lir::TerminatorKind::ExternCall:
          if (!validArguments(term)) return failure;
          break;
        case lir::TerminatorKind::IndirectCall:
          if (!validArguments(term) ||
              !validSignature(term.indirectReturnCarrier(), term.indirectParameterCarriers())) {
            return failure;
          }
          break;
        default:
          break;
      }
    }
  }
  return zc::none;
}

/// \brief Lowers one constant operand to its LLVM constant.
///
/// An aggregate constant lowers to a literal ConstantStruct whose elements are
/// the lowered field constants, recursing for a nested aggregate. The carrier
/// is guaranteed aggregate by AggregateConstant::from, so the llvmType result
/// is a StructType.
::llvm::Constant* lowerString(::llvm::Module& module, const lir::StringConstant& literal) {
  const auto bytes = literal.bytes();
  const char* data = bytes.size() == 0 ? "" : reinterpret_cast<const char*>(bytes.begin());
  auto* value = ::llvm::ConstantDataArray::getString(
      module.getContext(), ::llvm::StringRef(data, bytes.size()), /*AddNull=*/true);
  return new ::llvm::GlobalVariable(module, value->getType(), true,
                                    ::llvm::GlobalValue::PrivateLinkage, value, ".str");
}

::llvm::Constant* lowerConstant(::llvm::Module& module, const lir::AggregateTypeTable& types,
                                const lir::Operand& operand) {
  auto& context = module.getContext();
  if (operand.isNullPointerConstant()) {
    return ::llvm::ConstantPointerNull::get(::llvm::PointerType::get(
        context, operand.nullPointerConstantValue().carrier().pointerAddressSpace()));
  }
  if (operand.isStringConstant()) { return lowerString(module, operand.stringConstantValue()); }
  if (operand.isFloatConstant()) {
    const auto& floatConstant = operand.floatConstantValue();
    const bool isBinary32 = floatConstant.carrier().floatFormat() == lir::FloatFormat::Binary32;
    ::llvm::APFloat apf(isBinary32 ? ::llvm::APFloat::IEEEsingle() : ::llvm::APFloat::IEEEdouble(),
                        ::llvm::APInt(isBinary32 ? 32 : 64, floatConstant.bits()));
    return ::llvm::ConstantFP::get(context, apf);
  }
  if (operand.isAggregateConstant()) {
    const auto& aggregateConstant = operand.aggregateConstantValue();
    zc::Vector<::llvm::Constant*> fieldValues;
    for (const auto& field : aggregateConstant.fields()) {
      fieldValues.add(lowerConstant(module, types, field));
    }
    ::llvm::ArrayRef<::llvm::Constant*> fieldRef(fieldValues.begin(), fieldValues.size());
    return ::llvm::ConstantStruct::get(
        ::llvm::cast<::llvm::StructType>(llvmType(context, types, aggregateConstant.carrier())),
        fieldRef);
  }
  auto* type = integerType(context, operand.constantValue().carrier().integerWidth());
  return ::llvm::ConstantInt::get(type, operand.constantValue().bits(), /*IsSigned=*/false);
}

/// \brief Registers the supported object emitters exactly once per process.
void initializeTargets() {
  static const bool initialized = [] {
    LLVMInitializeX86TargetInfo();
    LLVMInitializeX86Target();
    LLVMInitializeX86TargetMC();
    LLVMInitializeX86AsmPrinter();
    LLVMInitializeAArch64TargetInfo();
    LLVMInitializeAArch64Target();
    LLVMInitializeAArch64TargetMC();
    LLVMInitializeAArch64AsmPrinter();
    return true;
  }();
  (void)initialized;
}

void optimizeModule(::llvm::Module& module, ::llvm::TargetMachine& target, OptLevel level) {
  ::llvm::LoopAnalysisManager loops;
  ::llvm::FunctionAnalysisManager functions;
  ::llvm::CGSCCAnalysisManager callGraph;
  ::llvm::ModuleAnalysisManager modules;
  ::llvm::PassBuilder builder(&target);
  builder.registerLoopAnalyses(loops);
  builder.registerFunctionAnalyses(functions);
  builder.registerCGSCCAnalyses(callGraph);
  builder.registerModuleAnalyses(modules);
  builder.crossRegisterProxies(loops, functions, callGraph, modules);

  ::llvm::ModulePassManager passes;
  passes.addPass(::llvm::createModuleToFunctionPassAdaptor(::llvm::PromotePass()));
  constexpr unsigned optLevelCount = 4;
  const ::llvm::OptimizationLevel levels[optLevelCount] = {
      ::llvm::OptimizationLevel::O0, ::llvm::OptimizationLevel::O1, ::llvm::OptimizationLevel::O2,
      ::llvm::OptimizationLevel::O3};
  if (level != OptLevel::O0) {
    passes.addPass(builder.buildPerModuleDefaultPipeline(levels[static_cast<unsigned>(level)]));
  }
  passes.run(module, modules);
}

bool constantHasUndefOrPoison(const ::llvm::Constant* value) {
  if (value == nullptr) return false;
  if (::llvm::isa<::llvm::UndefValue>(value) || ::llvm::isa<::llvm::PoisonValue>(value)) {
    return true;
  }
  for (unsigned index = 0; index < value->getNumOperands(); ++index) {
    auto* operand = ::llvm::dyn_cast<::llvm::Constant>(value->getOperand(index));
    if (operand != nullptr && constantHasUndefOrPoison(operand)) return true;
  }
  return false;
}

zc::Maybe<zc::String> forbiddenIrFailure(const ::llvm::Module& module,
                                         bool inspectInstructionOperands) {
  for (const auto& global : module.globals()) {
    const ::llvm::StringRef name = global.getName();
    if (name == "llvm.global_ctors" || name == "llvm.global_dtors" || name == "__mod_init_func" ||
        name.starts_with("llvm.global_ctors") || name.starts_with("llvm.global_dtors")) {
      return zc::str("LLVM module contains a forbidden initialization global: ", name.str());
    }
    if (global.hasSection()) {
      const ::llvm::StringRef section = global.getSection();
      if (section == ".init_array" || section.starts_with(".init_array") ||
          section == "__mod_init_func" || section.contains("__mod_init_func")) {
        return zc::str("LLVM global uses a forbidden initialization section: ", section.str());
      }
    }
    if (global.hasInitializer() && constantHasUndefOrPoison(global.getInitializer())) {
      return zc::str("LLVM global initializer contains undef or poison: ", name.str());
    }
  }
  if (inspectInstructionOperands) {
    for (const auto& function : module.functions()) {
      for (const auto& block : function) {
        for (const auto& instruction : block) {
          for (const auto& use : instruction.operands()) {
            const ::llvm::Value* operand = use.get();
            if (::llvm::isa<::llvm::UndefValue>(operand) ||
                ::llvm::isa<::llvm::PoisonValue>(operand)) {
              return zc::str("LLVM instruction contains undef or poison in ",
                             function.getName().str());
            }
          }
        }
      }
    }
  }
  return zc::none;
}

zc::Maybe<zc::String> llvmVerificationFailure(const ::llvm::Module& module) {
  std::string diagnostic;
  ::llvm::raw_string_ostream stream(diagnostic);
  if (!::llvm::verifyModule(module, &stream)) return zc::none;
  return zc::str("llvm::verifyModule reported a broken module: ", diagnostic.c_str());
}

}  // namespace

struct LlvmTranslator::Impl {
  // No retained LLVM state between translations; each translate() call owns its
  // own context and module so the translator is a pure function of its input.
};

LlvmTranslator::LlvmTranslator() : impl(zc::heap<Impl>()) {}
LlvmTranslator::~LlvmTranslator() noexcept = default;
LlvmTranslator::LlvmTranslator(LlvmTranslator&&) noexcept = default;
LlvmTranslator& LlvmTranslator::operator=(LlvmTranslator&&) noexcept = default;

LlvmTranslationResult LlvmTranslator::translate(
    const lir::Module& module, const target::VerifiedTargetSelection& targetSelection,
    OptLevel optLevel) {
  const auto functions = module.functions();
  const auto& aggregateTypes = module.aggregateTypes();
  if (functions.size() < 1 && module.globals().size() == 0 &&
      module.externalGlobals().size() == 0) {
    return LlvmTranslationResult::failure(
        zc::heapString("LIR module must contain at least one function or module global"));
  }
  ZC_IF_SOME(failure, llvmCarrierFailure(module)) {
    return LlvmTranslationResult::failure(zc::heapString(failure));
  }

  ZC_IF_SOME(finding, lir::LirStructuralVerifier::verify(module)) {
    return LlvmTranslationResult::failure(
        zc::str("invalid LIR structure (fault ", static_cast<unsigned>(finding.fault), ")"));
  }

  // RFC 0021 deterministic translation order.
  initializeTargets();

  // 1. Create one LLVM context and module.
  auto context = std::make_unique<::llvm::LLVMContext>();
  auto llvmModule = std::make_unique<::llvm::Module>("zom.module", *context);

  const auto& spec = targetSelection.targetSpec();
  const ::llvm::Triple parsedTriple(spec.triple().cStr());
  if ((spec.objectFormat() == target::ObjectFormat::Elf && !parsedTriple.isOSBinFormatELF()) ||
      (spec.objectFormat() == target::ObjectFormat::MachO && !parsedTriple.isOSBinFormatMachO()) ||
      (spec.objectFormat() != target::ObjectFormat::Elf &&
       spec.objectFormat() != target::ObjectFormat::MachO)) {
    return LlvmTranslationResult::failure(zc::heapString("LLVM target object format mismatch"));
  }
  std::string lookupError;
  const ::llvm::Target* target = ::llvm::TargetRegistry::lookupTarget(parsedTriple, lookupError);
  if (target == nullptr) {
    return LlvmTranslationResult::failure(
        zc::str("no LLVM target for ", spec.triple(), ": ", lookupError.c_str()));
  }
  ::llvm::SubtargetFeatures features;
  for (const auto& feature : spec.features()) {
    features.AddFeature(feature.name().cStr(),
                        feature.state() == target::TargetFeatureState::Enabled);
  }
  const auto codegenLevel = ::llvm::CodeGenOpt::getLevel(static_cast<unsigned>(optLevel));
  if (!codegenLevel) {
    return LlvmTranslationResult::failure(zc::heapString("invalid LLVM optimization level"));
  }
  std::unique_ptr<::llvm::TargetMachine> targetMachine(target->createTargetMachine(
      parsedTriple, spec.cpu().cStr(), features.getString(), ::llvm::TargetOptions(),
      ::llvm::Reloc::PIC_, std::nullopt, *codegenLevel));
  if (!targetMachine) {
    return LlvmTranslationResult::failure(
        zc::heapString("failed to create selected TargetMachine"));
  }
  auto dataLayout = ::llvm::DataLayout::parse(spec.llvmDataLayout().cStr());
  if (!dataLayout) {
    auto reason = ::llvm::toString(dataLayout.takeError());
    return LlvmTranslationResult::failure(zc::str("invalid LLVM data layout: ", reason.c_str()));
  }
  if (!targetMachine->isCompatibleDataLayout(*dataLayout)) {
    return LlvmTranslationResult::failure(
        zc::str("verified data layout differs from the LLVM target for ", spec.triple()));
  }
  llvmModule->setTargetTriple(parsedTriple);
  llvmModule->setDataLayout(*dataLayout);

  // Declare all module bodies before emitting their instructions so local calls
  // can resolve their target directly by module index.
  zc::Vector<::llvm::Function*> llvmFunctions;
  for (const auto& candidate : functions) {
    ::llvm::Type* candidateReturn = llvmType(*context, aggregateTypes, candidate.returnCarrier());
    zc::Vector<::llvm::Type*> paramTypes;
    for (const auto& parameter : candidate.parameters()) {
      paramTypes.add(llvmType(*context, aggregateTypes, parameter.carrier()));
    }
    ::llvm::ArrayRef<::llvm::Type*> paramTypeRef(paramTypes.begin(), paramTypes.size());
    ::llvm::FunctionType* functionType =
        ::llvm::FunctionType::get(candidateReturn, paramTypeRef, /*isVarArg=*/false);
    // Internal LIR functions (for example a spawn entry thunk) map to LLVM
    // internal linkage so their symbols stay out of the export set; every
    // other function keeps the external linkage the module entry requires.
    const auto llvmLinkage = candidate.linkage() == lir::FunctionLinkage::Internal
                                 ? ::llvm::GlobalValue::InternalLinkage
                                 : ::llvm::GlobalValue::ExternalLinkage;
    ::llvm::Function* llvmFunction = ::llvm::Function::Create(
        functionType, llvmLinkage, candidate.symbolName().cStr(), llvmModule.get());
    if (candidate.visibility() == lir::FunctionVisibility::Hidden) {
      llvmFunction->setVisibility(::llvm::GlobalValue::HiddenVisibility);
    }
    llvmFunctions.add(llvmFunction);
    // Safe-reference attributes are attached only to module-defined functions;
    // ExternalSymbol C declarations are built separately and never receive
    // them. The structural verifier already validated the attribute shape.
    for (uint32_t parameterIndex = 0; parameterIndex < candidate.parameters().size();
         ++parameterIndex) {
      applyParameterAttributes(*context, llvmFunction->getArg(parameterIndex),
                               candidate.parameters()[parameterIndex].pointerAttributes());
    }
    applyReturnAttributes(*context, llvmFunction, candidate.returnPointerAttributes());
  }

  // The hosted runtime entry calls `zom.module_init(i32, ptr, ptr) -> i32`
  // with argc, argv, and envp and consumes its process status. Adapt a
  // zero-argument entry (ignoring the runtime arguments) or a non-i32 integer
  // result (converting it to i32) into that fixed ABI while keeping the
  // original LIR body internal.
  if (auto* entry = llvmModule->getFunction("zom.module_init");
      entry != nullptr && entry->getReturnType()->isIntegerTy()) {
    const bool nullary = entry->arg_empty();
    const bool argumentEntry =
        entry->arg_size() == 3 && entry->getArg(0)->getType()->isIntegerTy(32) &&
        entry->getArg(1)->getType()->isPointerTy() && entry->getArg(2)->getType()->isPointerTy();
    const bool adaptResult = !entry->getReturnType()->isIntegerTy(32);
    if (nullary || (argumentEntry && adaptResult)) {
      entry->setName("zom.module_init.body");
      entry->setLinkage(::llvm::GlobalValue::InternalLinkage);
      auto* returnType = ::llvm::Type::getInt32Ty(*context);
      auto* pointerType = ::llvm::PointerType::get(*context, 0);
      auto* functionType = ::llvm::FunctionType::get(
          returnType, {::llvm::Type::getInt32Ty(*context), pointerType, pointerType}, false);
      auto* wrapper = ::llvm::Function::Create(functionType, ::llvm::GlobalValue::ExternalLinkage,
                                               "zom.module_init", llvmModule.get());
      ::llvm::IRBuilder<> builder(::llvm::BasicBlock::Create(*context, "entry", wrapper));
      zc::Vector<::llvm::Value*> arguments;
      if (argumentEntry) {
        for (auto& argument : wrapper->args()) { arguments.add(&argument); }
      }
      ::llvm::ArrayRef<::llvm::Value*> argumentRef(arguments.begin(), arguments.size());
      auto* call = builder.CreateCall(entry, argumentRef);
      auto* result =
          call->getType() == returnType ? call : builder.CreateZExtOrTrunc(call, returnType);
      builder.CreateRet(result);
    }
  }

  zc::Vector<ExternalFunction> externalFunctions(module.externalSymbols().size());
  for (const auto& symbol : module.externalSymbols()) {
    auto declared = declareExternal(*llvmModule, aggregateTypes, symbol);
    if (declared == zc::none) {
      return LlvmTranslationResult::failure(
          zc::str("unsupported C ABI signature for ", symbol.symbol(), " on ", spec.triple()));
    }
    externalFunctions.add(zc::mv(ZC_ASSERT_NONNULL(declared)));
  }

  // Declare all vtables so initializers can reference any ancestor table.
  const auto vtables = module.vtables();
  auto* vtableElementType = ::llvm::PointerType::get(*context, 0);
  auto* vtableI64Type = ::llvm::Type::getInt64Ty(*context);
  auto* vtableI32Type = ::llvm::Type::getInt32Ty(*context);
  const auto slotZeroPointer = [&](::llvm::GlobalVariable* table) -> ::llvm::Constant* {
    ::llvm::Constant* indices[2] = {::llvm::ConstantInt::get(vtableI32Type, 0),
                                    ::llvm::ConstantInt::get(vtableI32Type, 3)};
    return ::llvm::ConstantExpr::getInBoundsGetElementPtr(
        table->getValueType(), table, ::llvm::ArrayRef<::llvm::Constant*>(indices, 2));
  };
  zc::Vector<::llvm::StructType*> vtableTypes(vtables.size());
  zc::Vector<::llvm::GlobalVariable*> llvmVtables(vtables.size());
  for (const auto& vtable : vtables) {
    const uint64_t slotCount = static_cast<uint64_t>(vtable.functionIndices().size()) +
                               vtable.superVtableOrdinals().size() + 1;
    auto* slotArray = ::llvm::ArrayType::get(vtableElementType, slotCount);
    auto* structType =
        ::llvm::StructType::get(*context, {vtableI64Type, vtableI64Type, vtableI64Type, slotArray});
    vtableTypes.add(structType);
    auto* global = new ::llvm::GlobalVariable(*llvmModule, structType, /*isConstant=*/true,
                                              ::llvm::GlobalValue::PrivateLinkage,
                                              /*Initializer=*/nullptr, ".vtable");
    llvmVtables.add(global);
  }

  // Each table is `{size, align, marker_bitmap, [method..., ancestor..., drop]}`.
  for (size_t index = 0; index < vtables.size(); ++index) {
    const auto& vtable = vtables[index];
    auto* global = llvmVtables[index];
    auto* structType = vtableTypes[index];
    zc::Vector<::llvm::Constant*> slots;
    for (const auto fnIndex : vtable.functionIndices()) {
      if (fnIndex == lir::kNullVtableFunctionIndex) {
        slots.add(
            ::llvm::ConstantPointerNull::get(::llvm::cast<::llvm::PointerType>(vtableElementType)));
        continue;
      }
      if (fnIndex >= llvmFunctions.size()) {
        return LlvmTranslationResult::failure(zc::heapString("vtable function index out of range"));
      }
      slots.add(llvmFunctions[fnIndex]);
    }
    for (const auto superOrdinal : vtable.superVtableOrdinals()) {
      if (superOrdinal == 0 || superOrdinal > llvmVtables.size()) {
        return LlvmTranslationResult::failure(zc::heapString("super vtable ordinal out of range"));
      }
      slots.add(slotZeroPointer(llvmVtables[superOrdinal - 1]));
    }
    const uint32_t dropThunk = vtable.dropThunkFunction();
    if (dropThunk >= llvmFunctions.size()) {
      return LlvmTranslationResult::failure(zc::heapString("vtable drop thunk out of range"));
    }
    slots.add(llvmFunctions[dropThunk]);
    auto* slotArrayType = ::llvm::cast<::llvm::ArrayType>(structType->getElementType(3));
    if (slots.size() != slotArrayType->getNumElements()) {
      return LlvmTranslationResult::failure(zc::heapString("vtable slot count mismatch"));
    }
    auto* arrayValue = ::llvm::ConstantArray::get(slotArrayType, {slots.begin(), slots.size()});
    global->setInitializer(::llvm::ConstantStruct::get(
        structType,
        {::llvm::ConstantInt::get(vtableI64Type, vtable.concreteSizeBytes()),
         ::llvm::ConstantInt::get(vtableI64Type, vtable.concreteAlignment()),
         ::llvm::ConstantInt::get(vtableI64Type, vtable.markerBitmapProof().markerBitmap),
         arrayValue}));
  }

  // 3c. Emit one LLVM global per LIR global data entry. Source bindings carry
  //     their deterministic symbol, linkage, and visibility; the GlobalAddr
  //     and GlobalLoad statements lower to the global's address and value.
  const auto globals = module.globals();
  zc::Vector<::llvm::GlobalVariable*> llvmGlobals;
  for (const auto& global : globals) {
    if (!global.value().isConstant()) {
      return LlvmTranslationResult::failure(
          zc::heapString("LIR global data entry does not hold a constant operand"));
    }
    const auto& value = global.value();
    ::llvm::Constant* initializer = lowerConstant(*llvmModule, aggregateTypes, value);
    if (initializer == nullptr) {
      return LlvmTranslationResult::failure(
          zc::heapString("LIR global data entry has no LLVM constant initializer"));
    }
    ::llvm::Type* valueType = llvmType(*context, aggregateTypes, value.constantCarrier());
    const auto llvmLinkage = global.linkage() == lir::GlobalLinkage::External
                                 ? ::llvm::GlobalValue::ExternalLinkage
                                 : ::llvm::GlobalValue::InternalLinkage;
    auto* globalVar = new ::llvm::GlobalVariable(
        *llvmModule, valueType,
        /*isConstant=*/global.storageClass() == lir::GlobalStorageClass::ReadOnly, llvmLinkage,
        initializer, global.symbol().cStr());
    globalVar->setVisibility(::llvm::GlobalValue::DefaultVisibility);
    if (global.alignmentBytes() != 0) {
      globalVar->setAlignment(::llvm::Align(global.alignmentBytes()));
    }
    llvmGlobals.add(globalVar);
  }
  for (size_t index = 0; index < globals.size(); ++index) {
    const auto& global = globals[index];
    auto* emitted = llvmGlobals[index];
    const auto expectedLinkage = global.linkage() == lir::GlobalLinkage::External
                                     ? ::llvm::GlobalValue::ExternalLinkage
                                     : ::llvm::GlobalValue::InternalLinkage;
    const bool alignmentMatches = global.alignmentBytes() == 0
                                      ? !emitted->getAlign().has_value()
                                      : emitted->getAlign().has_value() &&
                                            emitted->getAlign()->value() == global.alignmentBytes();
    if (emitted->getName() != ::llvm::StringRef(global.symbol().cStr()) ||
        emitted->getLinkage() != expectedLinkage ||
        emitted->getVisibility() != ::llvm::GlobalValue::DefaultVisibility ||
        emitted->isConstant() != (global.storageClass() == lir::GlobalStorageClass::ReadOnly) ||
        !emitted->hasInitializer() || !alignmentMatches ||
        emitted->getValueType() !=
            llvmType(*context, aggregateTypes, global.value().constantCarrier())) {
      return LlvmTranslationResult::failure(
          zc::str("LLVM global emission disagrees with LIR global ", global.symbol()));
    }
    if (constantHasUndefOrPoison(emitted->getInitializer())) {
      return LlvmTranslationResult::failure(
          zc::str("LLVM global initializer contains undef or poison: ", global.symbol()));
    }
  }

  const auto externalGlobals = module.externalGlobals();
  zc::Vector<::llvm::GlobalVariable*> llvmExternalGlobals;
  for (const auto& external : externalGlobals) {
    ::llvm::Type* valueType = llvmType(*context, aggregateTypes, external.carrier());
    auto* declaration = new ::llvm::GlobalVariable(
        *llvmModule, valueType, /*isConstant=*/true, ::llvm::GlobalValue::ExternalLinkage,
        /*Initializer=*/nullptr, external.symbol().cStr());
    declaration->setVisibility(::llvm::GlobalValue::DefaultVisibility);
    if (external.alignmentBytes() != 0) {
      declaration->setAlignment(::llvm::Align(external.alignmentBytes()));
    }
    llvmExternalGlobals.add(declaration);
    if (declaration->getName() != ::llvm::StringRef(external.symbol().cStr()) ||
        declaration->getLinkage() != ::llvm::GlobalValue::ExternalLinkage ||
        declaration->getVisibility() != ::llvm::GlobalValue::DefaultVisibility ||
        !declaration->isConstant() || declaration->hasInitializer() || declaration->hasSection() ||
        declaration->getValueType() != valueType ||
        (external.alignmentBytes() != 0 &&
         (!declaration->getAlign().has_value() ||
          declaration->getAlign()->value() != external.alignmentBytes()))) {
      return LlvmTranslationResult::failure(
          zc::str("LLVM external global declaration disagrees with LIR ", external.symbol()));
    }
  }

  // Emit each function body.
  for (size_t functionIndex = 0; functionIndex < functions.size(); ++functionIndex) {
    const auto& function = functions[functionIndex];
    ::llvm::Function* llvmFunction = llvmFunctions[functionIndex];
    const auto blocks = function.blocks();

    ::llvm::IntegerType* returnType =
        function.returnCarrier().kind() == lir::ValueTypeKind::Integer
            ? integerType(*context, function.returnCarrier().integerWidth())
            : nullptr;

    // Declare slots and blocks once, then translate the constructs in each block.
    const auto parameters = function.parameters();
    const auto locals = function.locals();

    // Pass 1: create one LLVM block per LIR block (one-based dense ordinals).
    zc::Vector<::llvm::BasicBlock*> llvmBlocks;
    for (size_t index = 0; index < blocks.size(); ++index) {
      llvmBlocks.add(
          ::llvm::BasicBlock::Create(*context, index == 0 ? "entry" : "bb", llvmFunction));
    }
    auto blockFor = [&](lir::LirBlockId id) -> ::llvm::BasicBlock* {
      return llvmBlocks[id.ordinal() - 1];
    };
    ::llvm::BasicBlock* entryBlock = llvmBlocks[0];

    // The structural verifier requires dense one-based ordinals, with
    // parameters first. Keep the slots in declaration order for direct indexing.
    zc::Vector<::llvm::AllocaInst*> slots(parameters.size() + locals.size());
    auto allocateSlot = [&](lir::ValueType carrier) {
      auto* type = llvmType(*context, aggregateTypes, carrier);
      slots.add(new ::llvm::AllocaInst(type, /*AddrSpace=*/0, "slot", entryBlock));
    };
    for (const auto& parameter : parameters) { allocateSlot(parameter.carrier()); }
    auto slotFor = [&](uint32_t ordinal) -> ::llvm::AllocaInst* { return slots[ordinal - 1]; };
    for (size_t i = 0; i < parameters.size(); ++i) {
      auto* slot = slotFor(parameters[i].ordinal());
      new ::llvm::StoreInst(llvmFunction->getArg(static_cast<unsigned>(i)), slot,
                            /*isVolatile=*/false, entryBlock);
    }
    for (const auto& local : locals) { allocateSlot(local.carrier()); }
    zc::Vector<::llvm::AllocaInst*> sentinelSlots;
    for (const auto& sentinel : function.frameSentinels()) {
      const uint32_t size = sentinel.sizeBytes == 0 ? 1 : sentinel.sizeBytes;
      auto* arrayType = ::llvm::ArrayType::get(::llvm::Type::getInt8Ty(*context), size);
      auto* alloca = new ::llvm::AllocaInst(arrayType, /*AddrSpace=*/0, "sentinel", entryBlock);
      const uint32_t alignment = sentinel.alignmentBytes == 0 ? 1 : sentinel.alignmentBytes;
      alloca->setAlignment(::llvm::Align(alignment));
      new ::llvm::StoreInst(::llvm::Constant::getNullValue(arrayType), alloca,
                            /*isVolatile=*/false, entryBlock);
      sentinelSlots.add(alloca);
    }

    auto loadOperand = [&](const lir::Operand& operand,
                           ::llvm::BasicBlock* target) -> ::llvm::Value* {
      if (operand.isConstant()) { return lowerConstant(*llvmModule, aggregateTypes, operand); }
      auto* slot = slotFor(operand.localOrdinal());
      return new ::llvm::LoadInst(slot->getAllocatedType(), slot, "use", target);
    };

    // Pass 2: emit each block's statements then its terminator.
    for (size_t index = 0; index < blocks.size(); ++index) {
      const auto& source = blocks[index];
      ::llvm::BasicBlock* target = llvmBlocks[index];
      for (const auto& statement : source.statements()) {
        if (statement.kind() == lir::StatementKind::StoreField) {
          // Load the receiver pointer held by the base slot, then store the
          // value operand through it. The admitted one-field owner is one
          // scalar at offset zero; a non-zero offset steps byte-wise over the
          // opaque pointee with an i8 GEP. This statement has no destination
          // slot.
          auto* baseSlot = slotFor(statement.basePointerOrdinal());
          auto* fieldPointer =
              new ::llvm::LoadInst(baseSlot->getAllocatedType(), baseSlot, "fieldptr", target);
          ::llvm::Value* fieldAddress = fieldPointer;
          if (statement.fieldOffsetBytes() != 0) {
            ::llvm::Value* offset =
                ::llvm::ConstantInt::getSigned(::llvm::Type::getInt64Ty(*context),
                                               static_cast<int64_t>(statement.fieldOffsetBytes()));
            ::llvm::ArrayRef<::llvm::Value*> indices(offset);
            fieldAddress = ::llvm::GetElementPtrInst::Create(
                ::llvm::Type::getInt8Ty(*context), fieldPointer, indices, "fieldgep", target);
          }
          ::llvm::Value* written = loadOperand(statement.storedValue(), target);
          new ::llvm::StoreInst(written, fieldAddress, /*isVolatile=*/false, target);
          continue;
        }
        if (statement.kind() == lir::StatementKind::GlobalStore) {
          // LirStructuralVerifier::verify checks the GlobalStore target kind,
          // ordinal range, and carrier equality before LLVM translation.
          auto* globalVar = llvmGlobals[statement.globalOrdinal() - 1];
          ::llvm::Value* value = loadOperand(statement.value(), target);
          new ::llvm::StoreInst(value, globalVar, /*isVolatile=*/false, target);
          continue;
        }
        if (statement.kind() == lir::StatementKind::BoundsCheck) {
          // Compare the unsigned integer operands at pointer width. A false
          // check traps in an internal block and continues unreachable; no
          // declared LIR block is reachable from the failure edge.
          ::llvm::Value* index = loadOperand(statement.left(), target);
          ::llvm::Value* bound = loadOperand(statement.right(), target);
          auto* offsetType = llvmModule->getDataLayout().getIntPtrType(*context);
          if (index->getType() != offsetType) {
            index = ::llvm::CastInst::CreateIntegerCast(index, offsetType, false, "index", target);
          }
          if (bound->getType() != offsetType) {
            bound = ::llvm::CastInst::CreateIntegerCast(bound, offsetType, false, "bound", target);
          }
          const auto predicate = statement.comparisonOp() == lir::ComparisonOp::ULe
                                     ? ::llvm::CmpInst::ICMP_ULE
                                     : ::llvm::CmpInst::ICMP_ULT;
          auto* within = new ::llvm::ICmpInst(target, predicate, index, bound, "in_bounds");
          auto* next = ::llvm::BasicBlock::Create(*context, "index.ok", llvmFunction);
          auto* failed = ::llvm::BasicBlock::Create(*context, "index.fail", llvmFunction);
          ::llvm::BranchInst::Create(next, failed, within, target);
          auto* trap =
              ::llvm::Intrinsic::getOrInsertDeclaration(llvmModule.get(), ::llvm::Intrinsic::trap);
          ::llvm::CallInst::Create(trap, {}, "", failed);
          new ::llvm::UnreachableInst(*context, failed);
          target = next;
          continue;
        }
        auto* destination = slotFor(statement.destinationOrdinal());
        ::llvm::Value* stored = nullptr;
        if (statement.kind() == lir::StatementKind::ZeroInitialize) {
          stored = ::llvm::Constant::getNullValue(destination->getAllocatedType());
        } else if (statement.kind() == lir::StatementKind::OffsetAddress) {
          auto* base = loadOperand(statement.source(), target);
          auto* index = loadOperand(statement.right(), target);
          auto* offsetType = llvmModule->getDataLayout().getIntPtrType(*context);
          if (index->getType() != offsetType) {
            index = ::llvm::CastInst::CreateIntegerCast(index, offsetType, false, "index", target);
          }
          const auto bound = statement.addressIndexUpperBound();
          if (bound != 0) {
            auto* within =
                new ::llvm::ICmpInst(target, ::llvm::CmpInst::ICMP_ULT, index,
                                     ::llvm::ConstantInt::get(offsetType, bound), "in_bounds");
            auto* next = ::llvm::BasicBlock::Create(*context, "index.ok", llvmFunction);
            auto* failed = ::llvm::BasicBlock::Create(*context, "index.fail", llvmFunction);
            ::llvm::BranchInst::Create(next, failed, within, target);
            auto* trap = ::llvm::Intrinsic::getOrInsertDeclaration(llvmModule.get(),
                                                                   ::llvm::Intrinsic::trap);
            ::llvm::CallInst::Create(trap, {}, "", failed);
            new ::llvm::UnreachableInst(*context, failed);
            target = next;
          }
          auto* offset = ::llvm::BinaryOperator::CreateMul(
              index, ::llvm::ConstantInt::get(offsetType, statement.fieldOffsetBytes()), "offset",
              target);
          stored = ::llvm::GetElementPtrInst::Create(::llvm::Type::getInt8Ty(*context), base,
                                                     {offset}, "address", target);
        } else if (statement.kind() == lir::StatementKind::Compare) {
          ::llvm::Value* left = loadOperand(statement.left(), target);
          ::llvm::Value* right = loadOperand(statement.right(), target);
          // Defense in depth: pointer carriers must only use equality or the
          // unsigned address predicates. The LIR verifier rejects signed order
          // compares on pointers; refuse to emit one if a malformed module
          // reaches translation anyway.
          if (left->getType()->isPointerTy() &&
              (statement.comparisonOp() == lir::ComparisonOp::Lt ||
               statement.comparisonOp() == lir::ComparisonOp::Le ||
               statement.comparisonOp() == lir::ComparisonOp::Gt ||
               statement.comparisonOp() == lir::ComparisonOp::Ge)) {
            return LlvmTranslationResult::failure(zc::str(
                "LLVM translation rejected a signed ordering comparison on pointer operands"));
          }
          // IEEE-754 inequality is true for unordered operands, including
          // a NaN compared with itself. Other float comparisons are ordered.
          if (left->getType()->isFloatingPointTy()) {
            ::llvm::CmpInst::Predicate predicate = ::llvm::CmpInst::FCMP_OEQ;
            switch (statement.comparisonOp()) {
              case lir::ComparisonOp::Eq:
                predicate = ::llvm::CmpInst::FCMP_OEQ;
                break;
              case lir::ComparisonOp::Ne:
                predicate = ::llvm::CmpInst::FCMP_UNE;
                break;
              case lir::ComparisonOp::Lt:
                predicate = ::llvm::CmpInst::FCMP_OLT;
                break;
              case lir::ComparisonOp::Le:
                predicate = ::llvm::CmpInst::FCMP_OLE;
                break;
              case lir::ComparisonOp::Gt:
                predicate = ::llvm::CmpInst::FCMP_OGT;
                break;
              case lir::ComparisonOp::Ge:
                predicate = ::llvm::CmpInst::FCMP_OGE;
                break;
              case lir::ComparisonOp::ULt:
              case lir::ComparisonOp::ULe:
              case lir::ComparisonOp::UGt:
              case lir::ComparisonOp::UGe:
                return LlvmTranslationResult::failure(
                    zc::str("LLVM translation rejected an unsigned comparison on float operands"));
            }
            stored = ::llvm::CmpInst::Create(::llvm::Instruction::FCmp, predicate, left, right,
                                             "cmp", target);
          } else {
            ::llvm::CmpInst::Predicate predicate = ::llvm::CmpInst::ICMP_EQ;
            switch (statement.comparisonOp()) {
              case lir::ComparisonOp::Eq:
                predicate = ::llvm::CmpInst::ICMP_EQ;
                break;
              case lir::ComparisonOp::Ne:
                predicate = ::llvm::CmpInst::ICMP_NE;
                break;
              case lir::ComparisonOp::Lt:
                predicate = ::llvm::CmpInst::ICMP_SLT;
                break;
              case lir::ComparisonOp::Le:
                predicate = ::llvm::CmpInst::ICMP_SLE;
                break;
              case lir::ComparisonOp::Gt:
                predicate = ::llvm::CmpInst::ICMP_SGT;
                break;
              case lir::ComparisonOp::Ge:
                predicate = ::llvm::CmpInst::ICMP_SGE;
                break;
              case lir::ComparisonOp::ULt:
                predicate = ::llvm::CmpInst::ICMP_ULT;
                break;
              case lir::ComparisonOp::ULe:
                predicate = ::llvm::CmpInst::ICMP_ULE;
                break;
              case lir::ComparisonOp::UGt:
                predicate = ::llvm::CmpInst::ICMP_UGT;
                break;
              case lir::ComparisonOp::UGe:
                predicate = ::llvm::CmpInst::ICMP_UGE;
                break;
            }
            stored = ::llvm::CmpInst::Create(::llvm::Instruction::ICmp, predicate, left, right,
                                             "cmp", target);
          }
        } else if (statement.kind() == lir::StatementKind::Arithmetic) {
          ::llvm::Value* left = loadOperand(statement.left(), target);
          ::llvm::Value* right = loadOperand(statement.right(), target);
          ::llvm::Instruction::BinaryOps opcode = ::llvm::Instruction::Add;
          if (left->getType()->isFloatingPointTy()) {
            // Float operands select IEEE-754 arithmetic opcodes; the LIR
            // verifier admits only Add, Sub, Mul, Div, Rem for float carriers.
            switch (statement.arithmeticOp()) {
              case lir::ArithmeticOp::Add:
                opcode = ::llvm::Instruction::FAdd;
                break;
              case lir::ArithmeticOp::Sub:
                opcode = ::llvm::Instruction::FSub;
                break;
              case lir::ArithmeticOp::Mul:
                opcode = ::llvm::Instruction::FMul;
                break;
              case lir::ArithmeticOp::Div:
                opcode = ::llvm::Instruction::FDiv;
                break;
              case lir::ArithmeticOp::Rem:
                opcode = ::llvm::Instruction::FRem;
                break;
              default:
                return LlvmTranslationResult::failure(
                    zc::str("LLVM translation rejected a non-float arithmetic operation on float "
                            "operands"));
            }
          } else {
            switch (statement.arithmeticOp()) {
              case lir::ArithmeticOp::Add:
                opcode = ::llvm::Instruction::Add;
                break;
              case lir::ArithmeticOp::Sub:
                opcode = ::llvm::Instruction::Sub;
                break;
              case lir::ArithmeticOp::Mul:
                opcode = ::llvm::Instruction::Mul;
                break;
              case lir::ArithmeticOp::Div:
                opcode = ::llvm::Instruction::SDiv;
                break;
              case lir::ArithmeticOp::Rem:
                opcode = ::llvm::Instruction::SRem;
                break;
              case lir::ArithmeticOp::UDiv:
                opcode = ::llvm::Instruction::UDiv;
                break;
              case lir::ArithmeticOp::URem:
                opcode = ::llvm::Instruction::URem;
                break;
              case lir::ArithmeticOp::Shl:
                opcode = ::llvm::Instruction::Shl;
                break;
              case lir::ArithmeticOp::Shr:
                opcode = ::llvm::Instruction::AShr;
                break;
              case lir::ArithmeticOp::UShr:
                opcode = ::llvm::Instruction::LShr;
                break;
              case lir::ArithmeticOp::BitAnd:
                opcode = ::llvm::Instruction::And;
                break;
              case lir::ArithmeticOp::BitOr:
                opcode = ::llvm::Instruction::Or;
                break;
              case lir::ArithmeticOp::BitXor:
                opcode = ::llvm::Instruction::Xor;
                break;
              case lir::ArithmeticOp::Pow:
                // No integer machine operation exists for exponentiation; the
                // admitted lowering shapes never emit it.
                return LlvmTranslationResult::failure(
                    zc::str("LLVM translation rejected an unsupported arithmetic operation: Pow"));
            }
          }
          stored = ::llvm::BinaryOperator::Create(opcode, left, right, "arith", target);
        } else if (statement.kind() == lir::StatementKind::TakeAddress) {
          // The address of a whole alloca slot is the alloca pointer itself in
          // opaque-pointer LLVM; the folded owner slot is one scalar, so no GEP
          // is needed.
          stored = slotFor(statement.sourceOrdinal());
        } else if (statement.kind() == lir::StatementKind::LoadField) {
          // Load the receiver pointer held by the base slot, then load the field
          // through it. The admitted one-field owner is one scalar at offset
          // zero, so the read is a direct load; a non-zero offset would step
          // byte-wise over the opaque pointee with an i8 GEP.
          auto* baseSlot = slotFor(statement.basePointerOrdinal());
          auto* fieldPointer =
              new ::llvm::LoadInst(baseSlot->getAllocatedType(), baseSlot, "fieldptr", target);
          if (statement.fieldOffsetBytes() != 0) {
            ::llvm::Value* offset =
                ::llvm::ConstantInt::getSigned(::llvm::Type::getInt64Ty(*context),
                                               static_cast<int64_t>(statement.fieldOffsetBytes()));
            ::llvm::ArrayRef<::llvm::Value*> indices(offset);
            ::llvm::Value* fieldAddress = ::llvm::GetElementPtrInst::Create(
                ::llvm::Type::getInt8Ty(*context), fieldPointer, indices, "fieldgep", target);
            stored = new ::llvm::LoadInst(destination->getAllocatedType(), fieldAddress, "field",
                                          target);
          } else {
            stored = new ::llvm::LoadInst(destination->getAllocatedType(), fieldPointer, "field",
                                          target);
          }
        } else if (statement.kind() == lir::StatementKind::ExtractField) {
          // Load the aggregate-typed source slot, then extract one field at
          // its zero-based index. The destination carrier matches the field
          // type (LIR-verifier validated), so the extracted value's LLVM type
          // matches the destination slot.
          auto* sourceSlot = slotFor(statement.sourceOrdinal());
          auto* aggregate =
              new ::llvm::LoadInst(sourceSlot->getAllocatedType(), sourceSlot, "agg", target);
          stored = ::llvm::ExtractValueInst::Create(aggregate, {statement.fieldIndex()}, "field",
                                                    target);
        } else if (statement.kind() == lir::StatementKind::InsertField) {
          // Load the aggregate-typed slot, insert the stored value at the
          // field index, producing a new aggregate in the destination. The
          // aggregate and destination share one carrier, and the inserted
          // value's carrier matches the field type (LIR-verifier validated).
          auto* aggregateSlot = slotFor(statement.sourceOrdinal());
          auto* aggregate =
              new ::llvm::LoadInst(aggregateSlot->getAllocatedType(), aggregateSlot, "agg", target);
          ::llvm::Value* fieldValue = loadOperand(statement.storedValue(), target);
          stored = ::llvm::InsertValueInst::Create(aggregate, fieldValue, {statement.fieldIndex()},
                                                   "ins", target);
        } else if (statement.kind() == lir::StatementKind::GlobalLoad) {
          const uint32_t globalOrdinal = statement.globalOrdinal();
          if (globalOrdinal == 0 || globalOrdinal > llvmGlobals.size()) {
            return LlvmTranslationResult::failure(
                zc::heapString("global ordinal out of range in GlobalLoad statement"));
          }
          const auto& sourceGlobal = globals[globalOrdinal - 1];
          if (sourceGlobal.isZeroSizedSentinel()) {
            return LlvmTranslationResult::failure(
                zc::heapString("GlobalLoad cannot read from a zero-sized sentinel global"));
          }
          auto* globalVar = llvmGlobals[globalOrdinal - 1];
          if (globalVar->getValueType() != destination->getAllocatedType()) {
            return LlvmTranslationResult::failure(
                zc::heapString("GlobalLoad destination carrier disagrees with the global value"));
          }
          stored = new ::llvm::LoadInst(globalVar->getValueType(), globalVar, "global", target);
        } else if (statement.kind() == lir::StatementKind::VtableAddr) {
          // The vtable address is the global's address. Vtable ordinals are
          // one-based dense (LIR-verifier validated), so the vector index is
          // ordinal - 1.
          const uint32_t vtableIndex = statement.vtableOrdinal() - 1;
          if (vtableIndex >= llvmVtables.size()) {
            return LlvmTranslationResult::failure(
                zc::heapString("vtable ordinal out of range in VtableAddr statement"));
          }
          stored = slotZeroPointer(llvmVtables[vtableIndex]);
        } else if (statement.kind() == lir::StatementKind::FrameSentinelAddr) {
          const uint32_t sentinelIndex = statement.frameSentinelOrdinal() - 1;
          if (statement.frameSentinelOrdinal() == 0 || sentinelIndex >= sentinelSlots.size()) {
            return LlvmTranslationResult::failure(
                zc::heapString("frame sentinel ordinal out of range"));
          }
          stored = sentinelSlots[sentinelIndex];
        } else if (statement.kind() == lir::StatementKind::GlobalAddr) {
          // The global address is the private constant's address. Global
          // ordinals are one-based dense (LIR-verifier validated), so the
          // vector index is ordinal - 1.
          const uint32_t globalIndex = statement.globalOrdinal() - 1;
          if (globalIndex >= llvmGlobals.size()) {
            return LlvmTranslationResult::failure(
                zc::heapString("global ordinal out of range in GlobalAddr statement"));
          }
          stored = llvmGlobals[globalIndex];
        } else if (statement.kind() == lir::StatementKind::ExternalGlobalLoad) {
          const uint32_t globalOrdinal = statement.externalGlobalOrdinal();
          if (globalOrdinal == 0 || globalOrdinal > llvmExternalGlobals.size()) {
            return LlvmTranslationResult::failure(zc::heapString(
                "external global ordinal out of range in ExternalGlobalLoad statement"));
          }
          auto* globalVar = llvmExternalGlobals[globalOrdinal - 1];
          if (globalVar->getValueType() != destination->getAllocatedType()) {
            return LlvmTranslationResult::failure(zc::heapString(
                "ExternalGlobalLoad destination carrier disagrees with the global value"));
          }
          stored = new ::llvm::LoadInst(globalVar->getValueType(), globalVar, "global", target);
        } else if (statement.kind() == lir::StatementKind::ExternalGlobalAddr) {
          const uint32_t globalOrdinal = statement.externalGlobalOrdinal();
          if (globalOrdinal == 0 || globalOrdinal > llvmExternalGlobals.size()) {
            return LlvmTranslationResult::failure(zc::heapString(
                "external global ordinal out of range in ExternalGlobalAddr statement"));
          }
          stored = llvmExternalGlobals[globalOrdinal - 1];
        } else if (statement.kind() == lir::StatementKind::FunctionSymbolAddr) {
          // The function symbol is the internal LLVM function itself; its
          // address is a constant pointer. Function ordinals are one-based
          // dense (LIR-verifier validated), so the vector index is
          // ordinal - 1.
          const uint32_t functionIndex = statement.functionSymbolOrdinal() - 1;
          if (functionIndex >= llvmFunctions.size()) {
            return LlvmTranslationResult::failure(
                zc::heapString("function ordinal out of range in FunctionSymbolAddr statement"));
          }
          stored = llvmFunctions[functionIndex];
        } else if (statement.kind() == lir::StatementKind::VtableSlotLoad) {
          bool layoutFound = false;
          for (const auto& layout : module.interfaceVtableLayouts()) {
            if (layout.interfaceId != statement.vtableInterfaceId()) continue;
            layoutFound = true;
            const uint32_t slot = statement.vtableSlotIndex();
            bool roleValid = false;
            if (statement.vtableSlotRole() == lir::VtableSlotRole::Method) {
              roleValid = slot < layout.methodSlotCount;
            } else if (statement.vtableSlotRole() == lir::VtableSlotRole::Ancestor) {
              roleValid = slot >= layout.methodSlotCount &&
                          slot < layout.methodSlotCount + layout.ancestorSlotCount;
            } else {
              roleValid = slot == layout.methodSlotCount + layout.ancestorSlotCount;
            }
            if (slot >= layout.totalSlotCount || !roleValid) {
              return LlvmTranslationResult::failure(
                  zc::heapString("vtable slot load role or range mismatch"));
            }
            break;
          }
          if (!layoutFound) {
            return LlvmTranslationResult::failure(
                zc::heapString("vtable slot load interface layout missing"));
          }
          // Every vtable slot holds an opaque pointer, whether it names an
          // implementation method or an ancestor vtable.
          auto* vtableSlot = slotFor(statement.sourceOrdinal());
          auto* vtablePtr =
              new ::llvm::LoadInst(vtableSlot->getAllocatedType(), vtableSlot, "vtbl", target);
          ::llvm::Value* gepIndices[1] = {::llvm::ConstantInt::get(
              ::llvm::Type::getInt32Ty(*context), statement.vtableSlotIndex())};
          ::llvm::ArrayRef<::llvm::Value*> indices(gepIndices, 1);
          ::llvm::Value* slotPtr = ::llvm::GetElementPtrInst::Create(vtableElementType, vtablePtr,
                                                                     indices, "slotgep", target);
          stored = new ::llvm::LoadInst(vtableElementType, slotPtr, "fnptr", target);
        } else {
          stored = loadOperand(statement.value(), target);
        }
        new ::llvm::StoreInst(stored, destination, /*isVolatile=*/false, target);
      }
      const auto& terminator = source.terminator();
      switch (terminator.kind()) {
        case lir::TerminatorKind::Goto:
          ::llvm::BranchInst::Create(blockFor(terminator.gotoTarget()), target);
          break;
        case lir::TerminatorKind::CondBranch: {
          auto* conditionSlot = slotFor(terminator.conditionOrdinal());
          auto* condition = new ::llvm::LoadInst(conditionSlot->getAllocatedType(), conditionSlot,
                                                 "cond", target);
          ::llvm::BranchInst::Create(blockFor(terminator.condTrueTarget()),
                                     blockFor(terminator.condFalseTarget()), condition, target);
          break;
        }
        case lir::TerminatorKind::SwitchInt: {
          auto* slot = slotFor(terminator.switchDiscriminantOrdinal());
          auto* value = new ::llvm::LoadInst(slot->getAllocatedType(), slot, "tag", target);
          const auto arms = terminator.switchArms();
          auto* branch = ::llvm::SwitchInst::Create(
              value, blockFor(terminator.switchDefaultTarget()), arms.size(), target);
          auto* type = ::llvm::cast<::llvm::IntegerType>(value->getType());
          for (const auto& arm : arms) {
            branch->addCase(::llvm::ConstantInt::get(type, arm.bits), blockFor(arm.target));
          }
          break;
        }
        case lir::TerminatorKind::Call: {
          // Call a module-local defined function, passing zero, one, or a bounded
          // vector of integer arguments (each a constant or a load of a declared
          // slot); store the integer result into the destination slot, then
          // branch to the normal target.
          ::llvm::Function* callee = llvmFunctions[terminator.calleeIndex()];
          zc::Vector<::llvm::Value*> callArgs;
          for (const auto& argument : terminator.callArguments()) {
            callArgs.add(loadOperand(argument, target));
          }
          ::llvm::ArrayRef<::llvm::Value*> callArgsRef(callArgs.begin(), callArgs.size());
          if (terminator.hasCallDestination()) {
            auto* callResult = ::llvm::CallInst::Create(callee->getFunctionType(), callee,
                                                        callArgsRef, "call", target);
            auto* destination = slotFor(terminator.callDestinationOrdinal());
            new ::llvm::StoreInst(callResult, destination, /*isVolatile=*/false, target);
          } else {
            // A unit-returning call's result is discarded; emit the call with
            // no SSA name and store nothing.
            ::llvm::CallInst::Create(callee->getFunctionType(), callee, callArgsRef,
                                     /*NameStr=*/"", target);
          }
          ::llvm::BranchInst::Create(blockFor(terminator.callNormalTarget()), target);
          break;
        }
        case lir::TerminatorKind::IndirectCall: {
          // Call through a function pointer held in a local slot. The
          // signature comes from the terminator's return and parameter
          // carriers (LIR-verifier validated). Load the function pointer,
          // build the FunctionType, emit the call, store the result, and
          // branch to the normal target.
          auto* fnPtrSlot = slotFor(terminator.indirectCallPointerOrdinal());
          auto* fnPtr =
              new ::llvm::LoadInst(fnPtrSlot->getAllocatedType(), fnPtrSlot, "fnptr", target);
          ::llvm::Type* retTy =
              llvmType(*context, aggregateTypes, terminator.indirectReturnCarrier());
          zc::Vector<::llvm::Type*> paramTys;
          for (const auto& pc : terminator.indirectParameterCarriers()) {
            paramTys.add(llvmType(*context, aggregateTypes, pc));
          }
          ::llvm::ArrayRef<::llvm::Type*> paramTyRef(paramTys.begin(), paramTys.size());
          auto* fnTy = ::llvm::FunctionType::get(retTy, paramTyRef, /*isVarArg=*/false);
          zc::Vector<::llvm::Value*> callArgs;
          for (const auto& argument : terminator.callArguments()) {
            callArgs.add(loadOperand(argument, target));
          }
          ::llvm::ArrayRef<::llvm::Value*> callArgsRef(callArgs.begin(), callArgs.size());
          if (terminator.hasCallDestination()) {
            auto* callResult = ::llvm::CallInst::Create(fnTy, fnPtr, callArgsRef, "icall", target);
            auto* destination = slotFor(terminator.callDestinationOrdinal());
            new ::llvm::StoreInst(callResult, destination, /*isVolatile=*/false, target);
          } else {
            ::llvm::CallInst::Create(fnTy, fnPtr, callArgsRef, /*NameStr=*/"", target);
          }
          ::llvm::BranchInst::Create(blockFor(terminator.callNormalTarget()), target);
          break;
        }
        case lir::TerminatorKind::ReturnLocal: {
          auto* slot = slotFor(terminator.returnLocalOrdinal());
          auto* loaded = new ::llvm::LoadInst(slot->getAllocatedType(), slot, "value", target);
          ::llvm::ReturnInst::Create(*context, loaded, target);
          break;
        }
        case lir::TerminatorKind::ReturnInteger: {
          ::llvm::Constant* value = ::llvm::ConstantInt::get(
              returnType, terminator.returnIntegerValue().bits(), /*IsSigned=*/false);
          ::llvm::ReturnInst::Create(*context, value, target);
          break;
        }
        case lir::TerminatorKind::ReturnAggregate: {
          auto* type = ::llvm::cast<::llvm::StructType>(llvmFunction->getReturnType());
          const auto slots = terminator.returnAggregateSlots();
          ::llvm::Value* aggregate = ::llvm::ConstantAggregateZero::get(type);
          for (unsigned index = 0; index < slots.size(); ++index) {
            auto* fieldType = integerType(*context, slots[index].carrier().integerWidth());
            auto* value = ::llvm::ConstantInt::get(fieldType, slots[index].bits());
            aggregate = ::llvm::InsertValueInst::Create(aggregate, value, {index}, "agg", target);
          }
          ::llvm::ReturnInst::Create(*context, aggregate, target);
          break;
        }
        case lir::TerminatorKind::ReturnFloat: {
          auto* value = lowerConstant(*llvmModule, aggregateTypes,
                                      lir::Operand::constant(terminator.returnFloatValue()));
          ::llvm::ReturnInst::Create(*context, value, target);
          break;
        }
        case lir::TerminatorKind::ReturnString:
          ::llvm::ReturnInst::Create(
              *context, lowerString(*llvmModule, terminator.returnStringValue()), target);
          break;
        case lir::TerminatorKind::ReturnVoid:
          ::llvm::ReturnInst::Create(*context, target);
          break;
        case lir::TerminatorKind::Unreachable: {
          // Emit a trap so the program aborts if control flow reaches this
          // block, then an unreachable instruction to satisfy the LLVM
          // verifier (a block ending after a noreturn call needs a terminator).
          ::llvm::Function* trapFunc =
              ::llvm::Intrinsic::getOrInsertDeclaration(llvmModule.get(), ::llvm::Intrinsic::trap);
          ::llvm::CallInst::Create(trapFunc, {}, "", target);
          new ::llvm::UnreachableInst(*context, target);
          break;
        }
        case lir::TerminatorKind::ExternCall: {
          // Invoke the declared C symbol with the target's physical signature,
          // then store the logical result on the normal edge.
          const auto& external = externalFunctions[terminator.externSymbolOrdinal() - 1];
          zc::Vector<::llvm::Value*> callArgs;
          for (const auto& argument : terminator.callArguments()) {
            callArgs.add(loadOperand(argument, target));
          }
          ::llvm::IRBuilder<> builder(target);
          auto callResult = emitExternalCall(builder, *dataLayout, external, callArgs.asPtr(),
                                             terminator.variadicIntegers());
          if (callResult == zc::none) {
            return LlvmTranslationResult::failure(zc::str(
                "unsupported C ABI call for ", external.declaration->getName().str().c_str()));
          }
          if (external.declaration->doesNotReturn()) {
            builder.CreateUnreachable();
            break;
          }
          if (terminator.hasCallDestination()) {
            builder.CreateStore(ZC_ASSERT_NONNULL(callResult),
                                slotFor(terminator.callDestinationOrdinal()));
          }
          ::llvm::BranchInst::Create(blockFor(terminator.callNormalTarget()), target);
          break;
        }
      }
    }
  }

  ZC_IF_SOME(diagnostic, forbiddenIrFailure(*llvmModule, /*inspectInstructionOperands=*/true)) {
    return LlvmTranslationResult::failure(zc::mv(diagnostic));
  }
  ZC_IF_SOME(diagnostic, llvmVerificationFailure(*llvmModule)) {
    return LlvmTranslationResult::failure(zc::mv(diagnostic));
  }
  optimizeModule(*llvmModule, *targetMachine, optLevel);
  ZC_IF_SOME(diagnostic, forbiddenIrFailure(*llvmModule, /*inspectInstructionOperands=*/false)) {
    return LlvmTranslationResult::failure(zc::mv(diagnostic));
  }
  ZC_IF_SOME(diagnostic, llvmVerificationFailure(*llvmModule)) {
    return LlvmTranslationResult::failure(zc::mv(diagnostic));
  }

  // Only require the runtime archive member when an optimized call still uses
  // it. The declaration set is the authenticated LIR runtime domain; never
  // discover runtime dependencies from arbitrary LLVM symbol names.
  zc::Vector<zc::String> requiredRuntimeSymbols;
  for (const auto& symbol : module.externalSymbols()) {
    if (symbol.kind() != lir::ExternalSymbolKind::Runtime) continue;
    const auto* declaration = llvmModule->getFunction(symbol.symbol().cStr());
    if (declaration == nullptr || declaration->use_empty()) continue;
    requiredRuntimeSymbols.add(zc::str(symbol.symbol()));
  }
  for (size_t index = 1; index < requiredRuntimeSymbols.size(); ++index) {
    size_t position = index;
    while (position > 0 && compareRuntimeSymbolNames(requiredRuntimeSymbols[position - 1],
                                                     requiredRuntimeSymbols[position]) > 0) {
      zc::String previous = zc::mv(requiredRuntimeSymbols[position - 1]);
      requiredRuntimeSymbols[position - 1] = zc::mv(requiredRuntimeSymbols[position]);
      requiredRuntimeSymbols[position] = zc::mv(previous);
      --position;
    }
  }

  // 11. Materialize the verified IR to text for inspection and testing.
  std::string irBuffer;
  ::llvm::raw_string_ostream irStream(irBuffer);
  llvmModule->print(irStream, /*AAW=*/nullptr);
  irStream.flush();

  // 12. RFC 0021 ObjectEmission phase: lower the verified module to a native
  //     object file for the selected TargetMachine. A legacy PassManager is the
  //     supported entry point for addPassesToEmitFile; it writes the object bytes
  //     into an owned seekable buffer (raw_pwrite_stream). Object emission runs
  //     only after verifyModule succeeds, so no broken module reaches codegen.
  ::llvm::SmallVector<char, 0> objectBytes;
  ::llvm::raw_svector_ostream objectStream(objectBytes);
  {
    ::llvm::legacy::PassManager passManager;
    if (targetMachine->addPassesToEmitFile(passManager, objectStream, /*DwoOut=*/nullptr,
                                           ::llvm::CodeGenFileType::ObjectFile)) {
      return LlvmTranslationResult::failure(
          zc::heapString("selected TargetMachine cannot emit an object file for this module"));
    }
    passManager.run(*llvmModule);
  }
  if (objectBytes.empty()) {
    return LlvmTranslationResult::failure(zc::heapString("object emission produced no bytes"));
  }

  // 13. Publish only on success: the verified IR text and the native object bytes.
  auto objectCode = zc::heapArray<uint8_t>(objectBytes.size());
  for (size_t index = 0; index < objectBytes.size(); ++index) {
    objectCode[index] = static_cast<uint8_t>(objectBytes[index]);
  }
  return LlvmTranslationResult::success(zc::heapString(irBuffer.c_str()), zc::mv(objectCode),
                                        zc::mv(requiredRuntimeSymbols));
}

}  // namespace zomlang::compiler::backend::llvm
