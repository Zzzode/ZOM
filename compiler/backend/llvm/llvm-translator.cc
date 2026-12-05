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

#include "zc/core/map.h"

// This is the ONLY translation unit permitted to include `llvm/...` headers.
// Everything below the isolation wall is confined to this .cc; the public header
// exposes no LLVM type. std:: is used here because these are the LLVM ABI types
// (std::string, std::unique_ptr, llvm::raw_string_ostream); they never escape
// into a ZOM header.
#include <llvm/ADT/SmallVector.h>       // IWYU pragma: keep
#include <llvm/IR/BasicBlock.h>         // IWYU pragma: keep
#include <llvm/IR/Constants.h>          // IWYU pragma: keep
#include <llvm/IR/DataLayout.h>         // IWYU pragma: keep
#include <llvm/IR/DerivedTypes.h>       // IWYU pragma: keep
#include <llvm/IR/Function.h>           // IWYU pragma: keep
#include <llvm/IR/GlobalValue.h>        // IWYU pragma: keep
#include <llvm/IR/Instructions.h>       // IWYU pragma: keep
#include <llvm/IR/LLVMContext.h>        // IWYU pragma: keep
#include <llvm/IR/LegacyPassManager.h>  // IWYU pragma: keep
#include <llvm/IR/Module.h>             // IWYU pragma: keep
#include <llvm/IR/Type.h>               // IWYU pragma: keep
#include <llvm/IR/Verifier.h>           // IWYU pragma: keep
#include <llvm/MC/TargetRegistry.h>     // IWYU pragma: keep
#include <llvm/Support/CodeGen.h>       // IWYU pragma: keep
#include <llvm/Support/TargetSelect.h>  // IWYU pragma: keep
#include <llvm/Support/raw_ostream.h>   // IWYU pragma: keep
#include <llvm/Target/TargetMachine.h>  // IWYU pragma: keep
#include <llvm/Target/TargetOptions.h>  // IWYU pragma: keep
#include <llvm/TargetParser/Host.h>     // IWYU pragma: keep
#include <llvm/TargetParser/Triple.h>   // IWYU pragma: keep

#include <memory>
#include <optional>
#include <string>

namespace zomlang::compiler::backend::llvm {
namespace {

/// \brief Maps a closed LIR integer width to its bit count for LLVM iN types.
uint32_t bitCountFor(lir::IntegerBitWidth width) noexcept { return static_cast<uint32_t>(width); }

/// \brief Maps one LIR integer width to its LLVM iN type.
::llvm::IntegerType* integerType(::llvm::LLVMContext& context,
                                 lir::IntegerBitWidth width) noexcept {
  return ::llvm::Type::getIntNTy(context, bitCountFor(width));
}

// Aggregate layout ordinals are scoped to their LIR module. Check those
// references before LLVM type creation, which admits an empty literal struct.
bool aggregateCarriersBelongToModule(const lir::Module& module) {
  const auto& types = module.aggregateTypes();
  const auto validOperand = [&](const lir::Operand& operand) {
    return !operand.isAggregateConstant() || types.contains(operand.constantCarrier());
  };
  const auto validSignature = [&](lir::ValueType result,
                                  zc::ArrayPtr<const lir::ValueType> parameters) {
    if (!types.contains(result)) return false;
    for (const auto parameter : parameters) {
      if (!types.contains(parameter)) return false;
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
    if (!types.contains(global.value().carrier())) return false;
  }
  for (const auto& function : module.functions()) {
    if (!types.contains(function.returnCarrier())) return false;
    for (const auto& parameter : function.parameters()) {
      if (!types.contains(parameter.carrier())) return false;
    }
    for (const auto& local : function.locals()) {
      if (!types.contains(local.carrier())) return false;
    }
    for (const auto& block : function.blocks()) {
      for (const auto& statement : block.statements()) {
        if (!validOperand(statement.left()) || !validOperand(statement.right())) return false;
      }
      const auto& term = block.terminator();
      switch (term.kind()) {
        case lir::TerminatorKind::Call:
          if (!validArguments(term)) return false;
          break;
        case lir::TerminatorKind::IndirectCall:
          if (!validArguments(term) ||
              !validSignature(term.indirectReturnCarrier(), term.indirectParameterCarriers())) {
            return false;
          }
          break;
        case lir::TerminatorKind::ExternCall:
          if (!validArguments(term) ||
              !validSignature(term.externReturnCarrier(), term.externParameterCarriers())) {
            return false;
          }
          break;
        default:
          break;
      }
    }
  }
  return true;
}

/// \brief Maps one LIR SSA carrier to its LLVM representation.
///
/// An opaque pointer carrier is a target pointer in its declared address space
/// (opaque-pointer LLVM, no pointee type); a float carrier maps to its
/// IEEE-754 LLVM type; an aggregate carrier maps to a literal struct whose
/// element types are the field carriers in declaration order (recursing for a
/// nested aggregate field); every other carrier is an integer today.
::llvm::Type* llvmType(::llvm::LLVMContext& context, const lir::AggregateTypeTable& types,
                       const lir::ValueType& carrier) noexcept {
  if (carrier.kind() == lir::ValueTypeKind::Pointer) {
    return ::llvm::PointerType::get(context, carrier.pointerAddressSpace());
  }
  if (carrier.kind() == lir::ValueTypeKind::Unit) { return ::llvm::Type::getVoidTy(context); }
  if (carrier.kind() == lir::ValueTypeKind::Float) {
    if (carrier.floatFormat() == lir::FloatFormat::Binary32) {
      return ::llvm::Type::getFloatTy(context);
    }
    return ::llvm::Type::getDoubleTy(context);
  }
  if (carrier.kind() == lir::ValueTypeKind::Aggregate) {
    zc::Vector<::llvm::Type*> fieldTypes;
    for (const auto& field : types.fields(carrier)) {
      fieldTypes.add(llvmType(context, types, field.type));
    }
    ::llvm::ArrayRef<::llvm::Type*> fieldRef(fieldTypes.begin(), fieldTypes.size());
    return ::llvm::StructType::get(context, fieldRef);
  }
  return integerType(context, carrier.integerWidth());
}

/// \brief Lowers one constant operand to its LLVM constant.
///
/// An aggregate constant lowers to a literal ConstantStruct whose elements are
/// the lowered field constants, recursing for a nested aggregate. The carrier
/// is guaranteed aggregate by AggregateConstant::from, so the llvmType result
/// is a StructType.
::llvm::Constant* lowerConstant(::llvm::LLVMContext& context, const lir::AggregateTypeTable& types,
                                const lir::Operand& operand) noexcept {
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
      fieldValues.add(lowerConstant(context, types, field));
    }
    ::llvm::ArrayRef<::llvm::Constant*> fieldRef(fieldValues.begin(), fieldValues.size());
    return ::llvm::ConstantStruct::get(
        ::llvm::cast<::llvm::StructType>(llvmType(context, types, aggregateConstant.carrier())),
        fieldRef);
  }
  auto* type = integerType(context, operand.constantValue().carrier().integerWidth());
  return ::llvm::ConstantInt::get(type, operand.constantValue().bits(), /*IsSigned=*/false);
}

/// \brief Ensures the host target is registered exactly once for this process.
///
/// Registration is idempotent in LLVM. We register the native target, its data
/// layout provider, and its asm printer so a host TargetMachine (the source of
/// the data layout for this minimal slice) can be created.
void ensureNativeTargetInitialized() {
  static const bool initialized = [] {
    ::llvm::InitializeNativeTarget();
    ::llvm::InitializeNativeTargetAsmPrinter();
    return true;
  }();
  (void)initialized;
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

LlvmTranslationResult LlvmTranslator::translate(const lir::Module& module) {
  const auto functions = module.functions();
  const auto& aggregateTypes = module.aggregateTypes();
  if (functions.size() < 1) {
    return LlvmTranslationResult::failure(
        zc::heapString("LIR module must contain at least one function"));
  }
  for (const auto& candidate : functions) {
    if (candidate.returnCarrier().kind() != lir::ValueTypeKind::Integer &&
        candidate.returnCarrier().kind() != lir::ValueTypeKind::Unit &&
        candidate.returnCarrier().kind() != lir::ValueTypeKind::Pointer &&
        candidate.returnCarrier().kind() != lir::ValueTypeKind::Float &&
        candidate.returnCarrier().kind() != lir::ValueTypeKind::Aggregate) {
      return LlvmTranslationResult::failure(zc::heapString(
          "LIR function return carrier must be an integer, float, unit, pointer, or aggregate"));
    }
  }
  // Each function is one of: the single-block integer-constant return
  // (scalar-initializer / callee shape) or a generic multi-block control-flow
  // function (conditional diamond, reducible while-loop, comparison-driven
  // conditional, or the two-block Call+Return caller) whose entry begins with a
  // Goto, a conditional branch, or a call.
  auto isSupportedShape = [](const lir::Function& candidate) -> bool {
    const auto candidateBlocks = candidate.blocks();
    // A multi-slot aggregate return is lowered only as a single entry block that
    // returns the bundle directly (mirroring the single-block scalar return). A
    // ReturnAggregate in any other position is not lowered in this slice, so
    // reject it before translation begins and the body emitter never reaches it.
    // The same single-block-only constraint applies to ReturnString: the body
    // emitter handles it only in the entry block of a one-block function.
    for (size_t index = 0; index < candidateBlocks.size(); ++index) {
      const auto terminatorKind = candidateBlocks[index].terminator().kind();
      if (terminatorKind == lir::TerminatorKind::ReturnAggregate ||
          terminatorKind == lir::TerminatorKind::ReturnString) {
        if (index != 0 || candidateBlocks.size() != 1) { return false; }
      }
    }
    if (candidateBlocks.size() == 1) {
      // A single-block function either returns an integer or float constant
      // (scalar initializer / constant-return callee), returns a local slot (a
      // one-parameter callee that returns its parameter), returns a multi-slot
      // aggregate bundle, or returns a string constant pointer.
      const auto kind = candidateBlocks[0].terminator().kind();
      return kind == lir::TerminatorKind::ReturnInteger ||
             kind == lir::TerminatorKind::ReturnFloat || kind == lir::TerminatorKind::ReturnLocal ||
             kind == lir::TerminatorKind::ReturnAggregate ||
             kind == lir::TerminatorKind::ReturnString || kind == lir::TerminatorKind::ReturnVoid;
    }
    if (candidateBlocks.size() < 2) { return false; }
    const auto entryKind = candidateBlocks[0].terminator().kind();
    return entryKind == lir::TerminatorKind::CondBranch || entryKind == lir::TerminatorKind::Goto ||
           entryKind == lir::TerminatorKind::Call ||
           entryKind == lir::TerminatorKind::IndirectCall ||
           entryKind == lir::TerminatorKind::ExternCall;
  };
  for (const auto& candidate : functions) {
    if (!isSupportedShape(candidate)) {
      return LlvmTranslationResult::failure(
          zc::heapString("LIR function is outside the supported translation shapes"));
    }
  }

  if (!aggregateCarriersBelongToModule(module)) {
    return LlvmTranslationResult::failure(
        zc::heapString("LIR aggregate carrier does not name a layout in this module"));
  }

  // RFC 0021 deterministic translation order.
  ensureNativeTargetInitialized();

  // 1. Create one LLVM context and module.
  auto context = std::make_unique<::llvm::LLVMContext>();
  auto llvmModule = std::make_unique<::llvm::Module>("zom.module", *context);

  // 2. Set the exact triple and data-layout. For this minimal slice they come
  //    from a host TargetMachine (the provisioned LLVM's default target). This
  //    is the documented boundary: RFC 0016 target selection will supply the
  //    verified triple/data-layout bytes in a later step.
  const std::string triple = ::llvm::sys::getDefaultTargetTriple();
  const ::llvm::Triple parsedTriple(triple);
  std::string lookupError;
  const ::llvm::Target* target = ::llvm::TargetRegistry::lookupTarget(parsedTriple, lookupError);
  if (target == nullptr) {
    return LlvmTranslationResult::failure(
        zc::str("no LLVM target for host triple: ", lookupError.c_str()));
  }
  ::llvm::TargetOptions options;
  std::unique_ptr<::llvm::TargetMachine> targetMachine(target->createTargetMachine(
      parsedTriple, "generic", "", options, std::optional<::llvm::Reloc::Model>()));
  if (!targetMachine) {
    return LlvmTranslationResult::failure(zc::heapString("failed to create host TargetMachine"));
  }
  llvmModule->setTargetTriple(parsedTriple);
  llvmModule->setDataLayout(targetMachine->createDataLayout());

  // 3. Declare every function first so a call can reference a defined callee by
  //    its module-local index. Each function's symbol is its LIR symbol name (a
  //    module-local name, the same documented boundary as the reserved
  //    module-initializer symbol); no external/synthetic symbol is invented.
  //    Carrier-to-LLVM-type mapping and constant lowering live in the anonymous
  //    namespace helpers above (llvmType / lowerConstant), which recurse through
  //    nested aggregate fields and so cannot be local lambdas.
  // The LLVM return type of one LIR function. A single-block ReturnAggregate
  // returns a literal struct whose element types are the slot carriers in slot
  // order (RFC 0021 carrier bundle); every other shape returns its scalar integer
  // carrier. The struct is an LLVM literal aggregate, not an LIR SSA value type.
  auto aggregateReturnSlots =
      [](const lir::Function& candidate) -> zc::Maybe<zc::ArrayPtr<const lir::IntegerConstant>> {
    const auto candidateBlocks = candidate.blocks();
    if (candidateBlocks.size() == 1 &&
        candidateBlocks[0].terminator().kind() == lir::TerminatorKind::ReturnAggregate) {
      return candidateBlocks[0].terminator().returnAggregateSlots();
    }
    return zc::none;
  };
  auto functionReturnType = [&](const lir::Function& candidate) -> ::llvm::Type* {
    ZC_IF_SOME(slots, aggregateReturnSlots(candidate)) {
      zc::Vector<::llvm::Type*> elementTypes(slots.size());
      for (const auto& slot : slots) {
        elementTypes.add(integerType(*context, slot.carrier().integerWidth()));
      }
      ::llvm::ArrayRef<::llvm::Type*> elementRef(elementTypes.begin(), elementTypes.size());
      return ::llvm::StructType::get(*context, elementRef);
    }
    if (candidate.returnCarrier().kind() == lir::ValueTypeKind::Unit) {
      return ::llvm::Type::getVoidTy(*context);
    }
    if (candidate.returnCarrier().kind() == lir::ValueTypeKind::Pointer) {
      return ::llvm::PointerType::get(*context, candidate.returnCarrier().pointerAddressSpace());
    }
    if (candidate.returnCarrier().kind() == lir::ValueTypeKind::Aggregate) {
      return llvmType(*context, aggregateTypes, candidate.returnCarrier());
    }
    if (candidate.returnCarrier().kind() == lir::ValueTypeKind::Float) {
      return llvmType(*context, aggregateTypes, candidate.returnCarrier());
    }
    return integerType(*context, candidate.returnCarrier().integerWidth());
  };
  zc::Vector<::llvm::Function*> llvmFunctions;
  for (const auto& candidate : functions) {
    ::llvm::Type* candidateReturn = functionReturnType(candidate);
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
    llvmFunctions.add(::llvm::Function::Create(functionType, llvmLinkage,
                                               candidate.symbolName().cStr(), llvmModule.get()));
  }

  // 3b. Emit one private global constant per vtable. Each vtable is an array
  //     of opaque pointers holding the impl method functions, in trait-method
  //     order. The VtableAddr statement lowers to the global's address.
  const auto vtables = module.vtables();
  zc::Vector<::llvm::GlobalVariable*> llvmVtables;
  for (const auto& vtable : vtables) {
    zc::Vector<::llvm::Constant*> methodConstants;
    for (const auto fnIndex : vtable.functionIndices()) {
      if (fnIndex >= llvmFunctions.size()) {
        return LlvmTranslationResult::failure(zc::heapString("vtable function index out of range"));
      }
      methodConstants.add(::llvm::ConstantExpr::getBitCast(llvmFunctions[fnIndex],
                                                           ::llvm::PointerType::get(*context, 0)));
    }
    ::llvm::ArrayRef<::llvm::Constant*> methodRef(methodConstants.begin(), methodConstants.size());
    auto* vtableArray = ::llvm::ConstantArray::get(
        ::llvm::ArrayType::get(::llvm::PointerType::get(*context, 0), methodConstants.size()),
        methodRef);
    auto* vtableGlobal = new ::llvm::GlobalVariable(
        *llvmModule, vtableArray->getType(),
        /*isConstant=*/true, ::llvm::GlobalValue::PrivateLinkage, vtableArray, ".vtable");
    llvmVtables.add(vtableGlobal);
  }

  // 3c. Emit one private global constant per global data entry. Each global is
  //     a literal struct holding the aggregate constant's fields; the
  //     GlobalAddr statement lowers to the global's address.
  const auto globals = module.globals();
  zc::Vector<::llvm::GlobalVariable*> llvmGlobals;
  for (const auto& global : globals) {
    const auto& aggregateConstant = global.value();
    zc::Vector<::llvm::Constant*> fieldValues;
    for (const auto& field : aggregateConstant.fields()) {
      fieldValues.add(lowerConstant(*context, aggregateTypes, field));
    }
    ::llvm::ArrayRef<::llvm::Constant*> fieldRef(fieldValues.begin(), fieldValues.size());
    auto* aggregateValue =
        ::llvm::ConstantStruct::get(::llvm::cast<::llvm::StructType>(llvmType(
                                        *context, aggregateTypes, aggregateConstant.carrier())),
                                    fieldRef);
    auto* globalVar = new ::llvm::GlobalVariable(
        *llvmModule, aggregateValue->getType(),
        /*isConstant=*/true, ::llvm::GlobalValue::PrivateLinkage, aggregateValue, ".global");
    llvmGlobals.add(globalVar);
  }

  // 4. Emit each function body.
  //
  // Lazily-declared freestanding runtime externs, deduplicated by symbol. An
  // ExternCall terminator resolves its runtime entry here on first use rather
  // than pre-declaring every possible runtime symbol.
  zc::HashMap<zc::StringPtr, ::llvm::Function*> externFunctions;
  auto externFunctionFor = [&](const lir::Terminator& terminator) -> ::llvm::Function* {
    const zc::StringPtr symbol = terminator.externSymbol();
    ZC_IF_SOME(function, externFunctions.find(symbol)) { return function; }
    zc::Vector<::llvm::Type*> paramTypes;
    for (const auto& carrier : terminator.externParameterCarriers()) {
      paramTypes.add(llvmType(*context, aggregateTypes, carrier));
    }
    ::llvm::ArrayRef<::llvm::Type*> paramTypeRef(paramTypes.begin(), paramTypes.size());
    ::llvm::FunctionType* functionType = ::llvm::FunctionType::get(
        llvmType(*context, aggregateTypes, terminator.externReturnCarrier()), paramTypeRef,
        /*isVarArg=*/false);
    auto* externFunction = ::llvm::Function::Create(
        functionType, ::llvm::GlobalValue::ExternalLinkage, symbol.cStr(), llvmModule.get());
    externFunctions.insert(symbol, externFunction);
    return externFunction;
  };
  for (size_t functionIndex = 0; functionIndex < functions.size(); ++functionIndex) {
    const auto& function = functions[functionIndex];
    ::llvm::Function* llvmFunction = llvmFunctions[functionIndex];
    const auto blocks = function.blocks();

    ::llvm::IntegerType* returnType =
        function.returnCarrier().kind() == lir::ValueTypeKind::Integer
            ? integerType(*context, function.returnCarrier().integerWidth())
            : nullptr;

    if (blocks.size() == 1 && blocks[0].terminator().kind() == lir::TerminatorKind::ReturnInteger) {
      // Single entry block returning the integer constant.
      ::llvm::BasicBlock* entryBlock = ::llvm::BasicBlock::Create(*context, "entry", llvmFunction);
      const auto& returnConstant = blocks[0].terminator().returnIntegerValue();
      ::llvm::Constant* value =
          ::llvm::ConstantInt::get(returnType, returnConstant.bits(), /*IsSigned=*/false);
      ::llvm::ReturnInst::Create(*context, value, entryBlock);
      continue;
    }

    if (blocks.size() == 1 && blocks[0].terminator().kind() == lir::TerminatorKind::ReturnFloat) {
      // Single entry block returning the floating-point constant. lowerConstant
      // materializes the IEEE-754 bit pattern in the carrier format, which is
      // exactly the function's declared return type.
      ::llvm::BasicBlock* entryBlock = ::llvm::BasicBlock::Create(*context, "entry", llvmFunction);
      const auto& returnConstant = blocks[0].terminator().returnFloatValue();
      ::llvm::Constant* value =
          lowerConstant(*context, aggregateTypes, lir::Operand::constant(returnConstant));
      ::llvm::ReturnInst::Create(*context, value, entryBlock);
      continue;
    }

    if (blocks.size() == 1 &&
        blocks[0].terminator().kind() == lir::TerminatorKind::ReturnAggregate) {
      // Single entry block returning a multi-slot bundle as a literal struct:
      // build the struct value from zeroinitializer and insertvalue each slot at
      // its monotone index, then return it. The function's declared return type
      // is the matching literal StructType.
      ::llvm::BasicBlock* entryBlock = ::llvm::BasicBlock::Create(*context, "entry", llvmFunction);
      auto* structType = ::llvm::dyn_cast<::llvm::StructType>(llvmFunction->getReturnType());
      const auto returnSlots = blocks[0].terminator().returnAggregateSlots();
      if (structType == nullptr || structType->getNumElements() != returnSlots.size()) {
        return LlvmTranslationResult::failure(
            zc::heapString("aggregate return type does not match its slot count"));
      }
      ::llvm::Value* aggregate = ::llvm::ConstantAggregateZero::get(structType);
      for (unsigned slotIndex = 0; slotIndex < returnSlots.size(); ++slotIndex) {
        auto* slotType = integerType(*context, returnSlots[slotIndex].carrier().integerWidth());
        ::llvm::Constant* slotValue =
            ::llvm::ConstantInt::get(slotType, returnSlots[slotIndex].bits(), /*IsSigned=*/false);
        aggregate =
            ::llvm::InsertValueInst::Create(aggregate, slotValue, {slotIndex}, "agg", entryBlock);
      }
      ::llvm::ReturnInst::Create(*context, aggregate, entryBlock);
      continue;
    }

    if (blocks.size() == 1 && blocks[0].terminator().kind() == lir::TerminatorKind::ReturnString) {
      // Single entry block returning a pointer to a null-terminated global
      // string constant. The UTF-8 bytes are emitted as a private
      // ConstantDataArray (with a trailing null) and the function returns its
      // address; the function's declared return type is an opaque pointer.
      ::llvm::BasicBlock* entryBlock = ::llvm::BasicBlock::Create(*context, "entry", llvmFunction);
      const auto bytes = blocks[0].terminator().returnStringValue().bytes();
      const char* data = bytes.size() == 0 ? "" : reinterpret_cast<const char*>(bytes.begin());
      ::llvm::StringRef stringRef(data, bytes.size());
      ::llvm::Constant* stringArray =
          ::llvm::ConstantDataArray::getString(*context, stringRef, /*AddNull=*/true);
      auto* global = new ::llvm::GlobalVariable(
          *llvmModule, stringArray->getType(),
          /*isConstant=*/true, ::llvm::GlobalValue::PrivateLinkage, stringArray, ".str");
      ::llvm::ReturnInst::Create(*context, global, entryBlock);
      continue;
    }

    // Generic multi-block control-flow function. Every parameter and body local
    // is materialized as an alloca in the entry block (the classic
    // locals-to-memory lowering, needing no SSA/phi reasoning); parameters store
    // their incoming argument, Assign/Compare statements store into a local, a
    // CondBranch loads its boolean condition local, a Call stores its callee's
    // integer result, and a ReturnLocal loads the result. This lowers any
    // reducible CFG built from Goto / CondBranch / Call / ReturnLocal over
    // Assign / Compare statements, keeping the RFC 0021 faithful block-by-block
    // translation.
    const auto parameters = function.parameters();
    const auto locals = function.locals();

    // Pass 1: create one LLVM block per LIR block (one-based dense ordinals).
    zc::Vector<::llvm::BasicBlock*> llvmBlocks;
    for (size_t index = 0; index < blocks.size(); ++index) {
      llvmBlocks.add(::llvm::BasicBlock::Create(*context, "bb", llvmFunction));
    }
    auto blockFor = [&](lir::LirBlockId id) -> ::llvm::BasicBlock* {
      return llvmBlocks[id.ordinal() - 1];
    };
    ::llvm::BasicBlock* entryBlock = llvmBlocks[0];

    // Alloca every local slot (parameters and body locals), keyed by ordinal, in
    // the entry block; then store each incoming argument into its slot.
    zc::HashMap<uint32_t, lir::ValueType> declaredCarriers;
    declaredCarriers.reserve(parameters.size() + locals.size());
    for (const auto& parameter : parameters) {
      declaredCarriers.findOrCreate(parameter.ordinal(), [&] {
        return decltype(declaredCarriers)::Entry{parameter.ordinal(), parameter.carrier()};
      });
    }
    for (const auto& local : locals) {
      declaredCarriers.findOrCreate(local.ordinal(), [&] {
        return decltype(declaredCarriers)::Entry{local.ordinal(), local.carrier()};
      });
    }
    zc::HashMap<uint32_t, ::llvm::AllocaInst*> slots;
    slots.reserve(parameters.size() + locals.size());
    auto slotFor = [&](uint32_t ordinal) -> ::llvm::AllocaInst* {
      return slots.findOrCreate(ordinal, [&] {
        ::llvm::Type* slotType = returnType;
        ZC_IF_SOME(carrier, declaredCarriers.find(ordinal)) {
          slotType = llvmType(*context, aggregateTypes, carrier);
        }
        return decltype(slots)::Entry{
            ordinal, new ::llvm::AllocaInst(slotType, /*AddrSpace=*/0, "slot", entryBlock)};
      });
    };
    for (size_t i = 0; i < parameters.size(); ++i) {
      auto* slot = slotFor(parameters[i].ordinal());
      new ::llvm::StoreInst(llvmFunction->getArg(static_cast<unsigned>(i)), slot,
                            /*isVolatile=*/false, entryBlock);
    }
    for (const auto& local : locals) { (void)slotFor(local.ordinal()); }

    auto loadOperand = [&](const lir::Operand& operand,
                           ::llvm::BasicBlock* target) -> ::llvm::Value* {
      if (operand.isConstant()) { return lowerConstant(*context, aggregateTypes, operand); }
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
        auto* destination = slotFor(statement.destinationOrdinal());
        ::llvm::Value* stored = nullptr;
        if (statement.kind() == lir::StatementKind::Compare) {
          ::llvm::Value* left = loadOperand(statement.left(), target);
          ::llvm::Value* right = loadOperand(statement.right(), target);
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
        } else if (statement.kind() == lir::StatementKind::VtableAddr) {
          // The vtable address is the global's address. Vtable ordinals are
          // one-based dense (LIR-verifier validated), so the vector index is
          // ordinal - 1.
          const uint32_t vtableIndex = statement.vtableOrdinal() - 1;
          if (vtableIndex >= llvmVtables.size()) {
            return LlvmTranslationResult::failure(
                zc::heapString("vtable ordinal out of range in VtableAddr statement"));
          }
          stored = llvmVtables[vtableIndex];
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
          // Load the vtable pointer from the base slot, then GEP to the slot
          // index and load the function pointer. The vtable is an array of
          // opaque pointers; the destination slot carries a pointer (LIR-
          // verifier validated), so the loaded type matches.
          auto* vtableSlot = slotFor(statement.sourceOrdinal());
          auto* vtablePtr =
              new ::llvm::LoadInst(vtableSlot->getAllocatedType(), vtableSlot, "vtbl", target);
          ::llvm::Value* gepIndices[1] = {::llvm::ConstantInt::get(
              ::llvm::Type::getInt32Ty(*context), statement.vtableSlotIndex())};
          ::llvm::ArrayRef<::llvm::Value*> indices(gepIndices, 1);
          ::llvm::Value* slotPtr = ::llvm::GetElementPtrInst::Create(
              ::llvm::PointerType::get(*context, 0), vtablePtr, indices, "slotgep", target);
          stored =
              new ::llvm::LoadInst(::llvm::PointerType::get(*context, 0), slotPtr, "fnptr", target);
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
        case lir::TerminatorKind::ReturnAggregate:
          // A multi-slot aggregate return is not lowered in this slice; the
          // shape gate above (isSupportedShape) rejects a function carrying it
          // before translation reaches here, so this arm is unreachable. The
          // literal-struct lowering is the next RFC 0021 step.
          ZC_UNREACHABLE;
        case lir::TerminatorKind::ReturnFloat:
          // A float constant return is lowered only as a single entry block;
          // the shape gate above (isSupportedShape) admits it only there, so a
          // multi-block function never reaches this arm.
          ZC_UNREACHABLE;
        case lir::TerminatorKind::ReturnString:
          // A string constant return is lowered only as a single entry block;
          // the shape gate above (isSupportedShape) rejects a multi-block
          // function carrying it before translation reaches here.
          ZC_UNREACHABLE;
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
          // Invoke a lazily-declared freestanding runtime entry, store its
          // integer result into the destination slot, then branch to the
          // normal target. The symbol and carriers are LIR-verified, so the
          // emitted FunctionType matches the runtime ABI.
          ::llvm::Function* externFunction = externFunctionFor(terminator);
          zc::Vector<::llvm::Value*> callArgs;
          for (const auto& argument : terminator.callArguments()) {
            callArgs.add(loadOperand(argument, target));
          }
          ::llvm::ArrayRef<::llvm::Value*> callArgsRef(callArgs.begin(), callArgs.size());
          auto* callResult = ::llvm::CallInst::Create(
              externFunction->getFunctionType(), externFunction, callArgsRef, "extcall", target);
          auto* destination = slotFor(terminator.callDestinationOrdinal());
          new ::llvm::StoreInst(callResult, destination, /*isVolatile=*/false, target);
          ::llvm::BranchInst::Create(blockFor(terminator.callNormalTarget()), target);
          break;
        }
      }
    }
  }

  // 10. Run mandatory LLVM module verification.
  std::string verifyBuffer;
  ::llvm::raw_string_ostream verifyStream(verifyBuffer);
  if (::llvm::verifyModule(*llvmModule, &verifyStream)) {
    verifyStream.flush();
    return LlvmTranslationResult::failure(
        zc::str("llvm::verifyModule reported a broken module: ", verifyBuffer.c_str()));
  }

  // 11. Materialize the verified IR to text for inspection and testing.
  std::string irBuffer;
  ::llvm::raw_string_ostream irStream(irBuffer);
  llvmModule->print(irStream, /*AAW=*/nullptr);
  irStream.flush();

  // 12. RFC 0021 ObjectEmission phase: lower the verified module to a native
  //     object file for the same host TargetMachine. A legacy PassManager is the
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
          zc::heapString("host TargetMachine cannot emit an object file for this module"));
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
  return LlvmTranslationResult::success(zc::heapString(irBuffer.c_str()), zc::mv(objectCode));
}

}  // namespace zomlang::compiler::backend::llvm
