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

#include "compiler/checker/facts/signature-facts.h"

namespace zomlang::compiler::checker::signature {

struct PatternPrimitive final {
  PrimitiveKind kind;
};
struct PatternTuple final {
  zc::Vector<TypeKeyPattern> elements;
};
struct PatternObject final {
  zc::Vector<PatternObjectField> fields;
};
struct PatternDynamicArray final {
  TypeKeyPattern element;
};
struct PatternSlice final {
  TypeKeyPattern element;
};
struct PatternFixedArray final {
  TypeKeyPattern element;
  uint64_t length;
};
struct PatternFunction final {
  PatternFunctionType function;
};
struct PatternNominal final {
  identity::DefId definition;
  zc::Vector<TypeKeyPattern> arguments;
};
struct PatternTypeParameter final {
  identity::GenericParameterKey parameter;
};
struct PatternUnion final {
  zc::Vector<TypeKeyPattern> alternatives;
};
struct PatternIntersection final {
  zc::Vector<TypeKeyPattern> conjuncts;
};
struct PatternReference final {
  Mutability mutability;
  TypeKeyPattern referent;
};
struct PatternRawPointer final {
  Mutability mutability;
  TypeKeyPattern pointee;
};
struct PatternExistential final {
  PatternExistentialType existential;
};
struct PatternInterfaceBound final {
  PatternInterfaceInstantiation interface;
};
struct PatternInterfaceSelf final {
  identity::DefId interface;
};
struct PatternParameter final {
  uint32_t index;
};

struct TypeKeyPattern::Impl final {
  explicit Impl(PatternPrimitive value) : value(value) {}
  explicit Impl(PatternTuple&& value) : value(zc::mv(value)) {}
  explicit Impl(PatternObject&& value) : value(zc::mv(value)) {}
  explicit Impl(PatternDynamicArray&& value) : value(zc::mv(value)) {}
  explicit Impl(PatternSlice&& value) : value(zc::mv(value)) {}
  explicit Impl(PatternFixedArray&& value) : value(zc::mv(value)) {}
  explicit Impl(PatternFunction&& value) : value(zc::mv(value)) {}
  explicit Impl(PatternNominal&& value) : value(zc::mv(value)) {}
  explicit Impl(PatternTypeParameter&& value) : value(zc::mv(value)) {}
  explicit Impl(PatternUnion&& value) : value(zc::mv(value)) {}
  explicit Impl(PatternIntersection&& value) : value(zc::mv(value)) {}
  explicit Impl(PatternReference&& value) : value(zc::mv(value)) {}
  explicit Impl(PatternRawPointer&& value) : value(zc::mv(value)) {}
  explicit Impl(PatternExistential&& value) : value(zc::mv(value)) {}
  explicit Impl(PatternInterfaceBound&& value) : value(zc::mv(value)) {}
  explicit Impl(PatternInterfaceSelf value) : value(value) {}
  explicit Impl(PatternParameter value) : value(value) {}

  zc::OneOf<PatternPrimitive, PatternTuple, PatternObject, PatternDynamicArray, PatternSlice,
            PatternFixedArray, PatternFunction, PatternNominal, PatternTypeParameter, PatternUnion,
            PatternIntersection, PatternReference, PatternRawPointer, PatternExistential,
            PatternInterfaceBound, PatternInterfaceSelf, PatternParameter>
      value;
};

}  // namespace zomlang::compiler::checker::signature
