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

#include "compiler/identity/canonical/header-type.h"
#include "zc/core/one-of.h"

namespace zomlang::compiler::identity::canonical_header_type_detail {

struct CanonicalNamedHeaderTypeData final {
  CanonicalNameReference name;
  zc::Vector<CanonicalHeaderTypeSyntax> arguments;
  bool operator==(const CanonicalNamedHeaderTypeData& other) const noexcept = default;
};

struct CanonicalObjectTypeMemberData final {
  SemanticIdentifier name;
  CanonicalHeaderTypeSyntax type;
  bool isMutable;
  bool isOptional;
  bool operator==(const CanonicalObjectTypeMemberData& other) const noexcept = default;
};

struct CanonicalAssociatedBindingData final {
  SemanticIdentifier name;
  CanonicalHeaderTypeSyntax type;
  bool operator==(const CanonicalAssociatedBindingData& other) const noexcept = default;
};

struct NamedTypeData final {
  CanonicalNamedHeaderType type;
  bool operator==(const NamedTypeData& other) const noexcept = default;
};
struct PredefinedTypeData final {
  PredefinedTypeKind kind;
  bool operator==(const PredefinedTypeData& other) const noexcept = default;
};
struct FunctionTypeData final {
  zc::Vector<CanonicalHeaderTypeSyntax> parameters;
  CanonicalHeaderTypeSyntax result;
  zc::Maybe<zc::Vector<CanonicalHeaderTypeSyntax>> raises;
  bool operator==(const FunctionTypeData& other) const noexcept = default;
};
struct UnionTypeData final {
  zc::Vector<CanonicalHeaderTypeSyntax> members;
  bool operator==(const UnionTypeData& other) const noexcept = default;
};
struct IntersectionTypeData final {
  zc::Vector<CanonicalHeaderTypeSyntax> members;
  bool operator==(const IntersectionTypeData& other) const noexcept = default;
};
struct FixedArrayTypeData final {
  CanonicalHeaderTypeSyntax element;
  uint64_t length;
  bool operator==(const FixedArrayTypeData& other) const noexcept = default;
};
struct DynamicArrayTypeData final {
  CanonicalHeaderTypeSyntax element;
  bool operator==(const DynamicArrayTypeData& other) const noexcept = default;
};
struct SliceTypeData final {
  CanonicalHeaderTypeSyntax element;
  bool operator==(const SliceTypeData& other) const noexcept = default;
};
struct OptionalTypeData final {
  CanonicalHeaderTypeSyntax element;
  uint8_t depth;
  bool operator==(const OptionalTypeData& other) const noexcept = default;
};
struct ReferenceTypeData final {
  ReferenceMutability mutability;
  CanonicalHeaderTypeSyntax element;
  bool operator==(const ReferenceTypeData& other) const noexcept = default;
};
struct RawPointerTypeData final {
  RawPointerMutability mutability;
  CanonicalHeaderTypeSyntax element;
  bool operator==(const RawPointerTypeData& other) const noexcept = default;
};
struct TypeQueryTypeData final {
  CanonicalNameReference name;
  bool operator==(const TypeQueryTypeData& other) const noexcept = default;
};
struct ObjectTypeData final {
  zc::Vector<CanonicalObjectTypeMember> members;
  bool operator==(const ObjectTypeData& other) const noexcept = default;
};
struct TupleTypeData final {
  zc::Vector<CanonicalHeaderTypeSyntax> elements;
  bool operator==(const TupleTypeData& other) const noexcept = default;
};
struct AssociatedProjectionTypeData final {
  CanonicalHeaderTypeSyntax base;
  zc::Maybe<CanonicalHeaderTypeSyntax> interfaceType;
  SemanticIdentifier member;
  bool operator==(const AssociatedProjectionTypeData& other) const noexcept = default;
};
struct DynamicTypeData final {
  CanonicalNamedHeaderType principal;
  zc::Vector<CanonicalNameReference> markers;
  zc::Vector<CanonicalAssociatedBinding> associatedBindings;
  bool operator==(const DynamicTypeData& other) const noexcept = default;
};

struct CanonicalHeaderTypeSyntaxData final {
  zc::OneOf<NamedTypeData, PredefinedTypeData, FunctionTypeData, UnionTypeData,
            IntersectionTypeData, FixedArrayTypeData, DynamicArrayTypeData, SliceTypeData,
            OptionalTypeData, ReferenceTypeData, RawPointerTypeData, TypeQueryTypeData,
            ObjectTypeData, TupleTypeData, AssociatedProjectionTypeData, DynamicTypeData>
      value;
};

}  // namespace zomlang::compiler::identity::canonical_header_type_detail
