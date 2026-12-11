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

#include "compiler/ast/generated/node-payload.h"
#include "compiler/basic/sort.h"
#include "compiler/checker/checker-bound-module-view.h"
#include "compiler/checker/facts/signature-facts-build-internal.h"
#include "compiler/identity/canonical/canonical-encoder.h"

namespace zomlang::compiler::checker::signature {

namespace detail {

SourceTypeBuilder::SourceTypeBuilder(
    const CheckerBoundModuleView& boundModule, const CheckerIdentityAuthority& identities,
    type::SemanticTypeStore& semanticTypes,
    zc::ArrayPtr<const identity::GenericParameterId> genericParameters,
    zc::Vector<SignatureSourceFailureRef>& sink, zc::Maybe<identity::DefId> contextualInterface,
    zc::Maybe<identity::SemanticTypeId> taskHandleType,
    const cross_module::ImportedSignatureView* importedSignatures, bool lexicalTypeScope,
    const VerifiedMarkerShapeInventory* markerShapes,
    zc::Maybe<zc::ArrayPtr<const SemanticSignature>> localSignatures,
    zc::Maybe<zc::Vector<identity::DefId>&> aliasStack,
    zc::Maybe<zc::Vector<ast::NodeId>&> projectionStack)
    : boundModule(boundModule),
      identities(identities),
      semanticTypes(semanticTypes),
      genericParameters(genericParameters),
      sink(sink),
      contextualInterface(zc::mv(contextualInterface)),
      taskHandleType(zc::mv(taskHandleType)),
      importedSignatures(importedSignatures),
      lexicalTypeScope(lexicalTypeScope),
      markerShapes(markerShapes),
      localSignatures(localSignatures),
      visitingAliases(aliasStack == zc::none ? ownedVisitingAliases
                                             : ZC_ASSERT_NONNULL(aliasStack)),
      visitingProjections(projectionStack == zc::none ? ownedVisitingProjections
                                                      : ZC_ASSERT_NONNULL(projectionStack)) {}

void SourceTypeBuilder::seedAlias(identity::DefId definition) {
  ZC_IREQUIRE(visitingAliases.empty(), "an alias can only seed an empty expansion stack");
  visitingAliases.add(definition);
}

template <typename DataBuilder, typename PatternBuilder>
zc::Maybe<BuiltSourceType> SourceTypeBuilder::buildUnary(ast::NodeId child, DataBuilder dataBuilder,
                                                         PatternBuilder patternBuilder) {
  auto built = build(child);
  if (built == zc::none) return zc::none;
  ZC_IF_SOME(value, built) {
    return intern(dataBuilder(value.type), patternBuilder(zc::mv(value.pattern)));
  }
  return zc::none;
}

zc::Maybe<BuiltSourceType> SourceTypeBuilder::build(ast::NodeId node) {
  const auto& tree = boundModule.tree();
  if (!tree.contains(node)) return zc::none;
  const auto& syntax = tree.node(node);
  switch (syntax.kind) {
    case ast::SyntaxKind::PredefinedTypeExpr:
      return buildPrimitive(syntax.payload.words[ast::kPredefinedTypeExprKindWord]);
    case ast::SyntaxKind::NamedTypeExpr:
      return buildNamed(node);
    case ast::SyntaxKind::AssociatedTypeProjectionExpr:
      return buildProjection(node);
    case ast::SyntaxKind::TupleTypeExpr:
      return buildTuple(syntax);
    case ast::SyntaxKind::ArrayTypeExpr:
      return buildArray(syntax);
    case ast::SyntaxKind::FixedArrayTypeExpr:
      return buildFixedArray(syntax.payload.words[ast::kFixedArrayTypeExprElemWord],
                             syntax.payload.words[ast::kFixedArrayTypeExprLenExprWord]);
    case ast::SyntaxKind::SliceArrayTypeExpr:
      return buildUnary(
          ast::NodeId(syntax.payload.words[ast::kSliceArrayTypeExprElemWord]),
          [](identity::SemanticTypeId element) {
            return type::semantic::TypeData(type::semantic::SliceTypeData{element});
          },
          [](TypeKeyPattern&& element) { return TypeKeyPattern::slice(zc::mv(element)); });
    case ast::SyntaxKind::ReferenceTypeExpr:
      return buildReference(syntax, false);
    case ast::SyntaxKind::RawPointerTypeExpr:
      return buildReference(syntax, true);
    case ast::SyntaxKind::FunctionTypeExpr:
      return buildFunction(syntax);
    case ast::SyntaxKind::UnionTypeExpr:
      return buildSet(ast::NodeList{syntax.payload.words[ast::kUnionTypeExprAltsFirstWord],
                                    syntax.payload.words[ast::kUnionTypeExprAltsSizeWord]},
                      true);
    case ast::SyntaxKind::IntersectionTypeExpr:
      return buildSet(ast::NodeList{syntax.payload.words[ast::kIntersectionTypeExprAltsFirstWord],
                                    syntax.payload.words[ast::kIntersectionTypeExprAltsSizeWord]},
                      false);
    case ast::SyntaxKind::ObjectTypeExpr:
      return buildObject(syntax);
    case ast::SyntaxKind::OptionalTypeExpr:
      return buildOptional(syntax);
    case ast::SyntaxKind::DynTypeExpr:
      return buildDyn(node);
    default:
      // The parser accepts type-expression forms the signature stage has no
      // producer for (`typeof x`, a function-type generic bound, ...). Drain
      // the annotation as unsupported so the caller's "declined with no
      // diagnostic" fallthrough never turns it into an invariant.
      ZC_IF_SOME(failure, signatureSourceFailure(
                              SignatureSourceDiagnostic::TypeExpressionSemanticsUnavailable,
                              boundModule, node, node)) {
        sink.add(zc::mv(failure));
      }
      return zc::none;
  }
}

zc::Maybe<BuiltSourceType> SourceTypeBuilder::intern(type::semantic::TypeData&& data,
                                                     TypeKeyPattern&& pattern) {
  auto admitted = semanticTypes.canonicalizeClosed(zc::mv(data));
  if (!admitted.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto interned = semanticTypes.intern(zc::mv(admitted.get<type::semantic::CanonicalTypeData>()));
  if (!interned.is<type::SemanticTypeInterned>()) return zc::none;
  return BuiltSourceType{interned.get<type::SemanticTypeInterned>().id, zc::mv(pattern)};
}

zc::Maybe<PrimitiveKind> SourceTypeBuilder::primitiveKindForWord(uint32_t kind) {
  switch (kind) {
    case 0:
      return PrimitiveKind::I8;
    case 1:
      return PrimitiveKind::I16;
    case 2:
      return PrimitiveKind::I32;
    case 3:
      return PrimitiveKind::I64;
    case 4:
      return PrimitiveKind::U8;
    case 5:
      return PrimitiveKind::U16;
    case 6:
      return PrimitiveKind::U32;
    case 7:
      return PrimitiveKind::U64;
    case 8:
      return PrimitiveKind::F32;
    case 9:
      return PrimitiveKind::F64;
    case 10:
      return PrimitiveKind::Bool;
    case 11:
      return PrimitiveKind::Str;
    case 12:
      return PrimitiveKind::Char;
    case 13:
      return PrimitiveKind::Null;
    case 14:
      return PrimitiveKind::Unit;
    case 15:
      return PrimitiveKind::Never;
    case 16:
      return PrimitiveKind::Any;
    default:
      return zc::none;
  }
}

zc::Maybe<BuiltSourceType> SourceTypeBuilder::buildPrimitive(uint32_t kind) {
  auto primitive = primitiveKindForWord(kind);
  if (primitive == zc::none) { return zc::none; }
  ZC_IF_SOME(value, primitive) {
    return intern(type::semantic::TypeData(type::semantic::PrimitiveTypeData{value}),
                  TypeKeyPattern::primitive(value));
  }
  return zc::none;
}

zc::Maybe<BuiltSourceType> SourceTypeBuilder::buildTuple(const ast::Node& syntax) {
  const auto& tree = boundModule.tree();
  const ast::NodeList elements{syntax.payload.words[ast::kTupleTypeExprElemsFirstWord],
                               syntax.payload.words[ast::kTupleTypeExprElemsSizeWord]};
  if (!tree.contains(elements)) return zc::none;
  if (elements.empty()) {
    constexpr auto unit = type::semantic::PrimitiveKind::Unit;
    return intern(type::semantic::TypeData(type::semantic::PrimitiveTypeData{unit}),
                  TypeKeyPattern::primitive(unit));
  }
  zc::Vector<identity::SemanticTypeId> elementTypes(elements.size);
  zc::Vector<TypeKeyPattern> elementPatterns(elements.size);
  for (const auto element : tree.list(elements)) {
    auto built = build(element);
    if (built == zc::none) return zc::none;
    ZC_IF_SOME(value, built) {
      elementTypes.add(value.type);
      elementPatterns.add(zc::mv(value.pattern));
    }
  }
  return intern(type::semantic::TypeData(type::semantic::TupleTypeData{zc::mv(elementTypes)}),
                TypeKeyPattern::tuple(zc::mv(elementPatterns)));
}

zc::Maybe<uint64_t> SourceTypeBuilder::arrayLength(ast::NodeId expression) const {
  const auto& tree = boundModule.tree();
  if (!tree.contains(expression)) return zc::none;
  const auto& syntax = tree.node(expression);
  if (syntax.kind != ast::SyntaxKind::IntLiteral) return zc::none;
  const auto base = syntax.payload.words[ast::kIntLiteralBaseWord];
  if (base != 2 && base != 8 && base != 10 && base != 16) return zc::none;
  const auto text = tree.bigInt(ast::BigIntId(syntax.payload.words[ast::kIntLiteralValueWord]));
  uint64_t value = 0;
  for (const auto character : text) {
    if (character == '_') continue;
    uint8_t digit = 0xff;
    if (character >= '0' && character <= '9') digit = static_cast<uint8_t>(character - '0');
    if (character >= 'a' && character <= 'f') {
      digit = static_cast<uint8_t>(character - 'a' + 10);
    }
    if (character >= 'A' && character <= 'F') {
      digit = static_cast<uint8_t>(character - 'A' + 10);
    }
    if (digit >= base || value > (UINT64_MAX - digit) / base) return zc::none;
    value = value * base + digit;
  }
  return value;
}

zc::Maybe<BuiltSourceType> SourceTypeBuilder::buildFixedArray(uint32_t elementWord,
                                                              uint32_t lengthWord) {
  auto length = arrayLength(ast::NodeId(lengthWord));
  if (length == zc::none) {
    // A fixed-array length must be an integer literal that fits in a
    // machine word. Every other length form is ordinary user input, so it
    // drains on the source-failure rail instead of falling through to a
    // signature invariant. The binder already reports this for callable
    // headers; field, class-member, and alias positions reach the checker
    // without that gate, so this is their single funnel.
    auto failure =
        signatureSourceFailure(SignatureSourceDiagnostic::ConstantExpressionNotAllowed, boundModule,
                               ast::NodeId(lengthWord), ast::NodeId(lengthWord));
    if (failure != zc::none) { sink.add(zc::mv(ZC_ASSERT_NONNULL(failure))); }
    return zc::none;
  }
  uint64_t value = 0;
  ZC_IF_SOME(admitted, length) { value = admitted; }
  auto element = build(ast::NodeId(elementWord));
  if (element == zc::none) return zc::none;
  ZC_IF_SOME(built, element) {
    return intern(type::semantic::TypeData(type::semantic::FixedArrayTypeData{built.type, value}),
                  TypeKeyPattern::fixedArray(zc::mv(built.pattern), value));
  }
  return zc::none;
}

zc::Maybe<BuiltSourceType> SourceTypeBuilder::buildArray(const ast::Node& syntax) {
  const ast::NodeId element(syntax.payload.words[ast::kArrayTypeExprElemWord]);
  return buildUnary(
      element,
      [](identity::SemanticTypeId value) {
        return type::semantic::TypeData(type::semantic::DynamicArrayTypeData{value});
      },
      [](TypeKeyPattern&& value) { return TypeKeyPattern::dynamicArray(zc::mv(value)); });
}

zc::Maybe<BuiltSourceType> SourceTypeBuilder::buildReference(const ast::Node& syntax, bool raw) {
  const auto elementWord = raw ? ast::kRawPointerTypeExprElemWord : ast::kReferenceTypeExprElemWord;
  const auto mutabilityWord =
      raw ? ast::kRawPointerTypeExprIsMutWord : ast::kReferenceTypeExprIsMutWord;
  const auto mutability =
      syntax.payload.words[mutabilityWord] != 0 ? Mutability::Mutable : Mutability::Const;
  auto element = build(ast::NodeId(syntax.payload.words[elementWord]));
  if (element == zc::none) return zc::none;
  ZC_IF_SOME(value, element) {
    if (raw) {
      return intern(
          type::semantic::TypeData(type::semantic::RawPointerTypeData{mutability, value.type}),
          TypeKeyPattern::rawPointer(mutability, zc::mv(value.pattern)));
    }
    return intern(
        type::semantic::TypeData(type::semantic::ReferenceTypeData{mutability, value.type}),
        TypeKeyPattern::reference(mutability, zc::mv(value.pattern)));
  }
  return zc::none;
}

zc::Maybe<BuiltSourceType> SourceTypeBuilder::buildFunction(const ast::Node& syntax) {
  const auto& tree = boundModule.tree();
  const ast::NodeList parameters{syntax.payload.words[ast::kFunctionTypeExprParamsFirstWord],
                                 syntax.payload.words[ast::kFunctionTypeExprParamsSizeWord]};
  if (!tree.contains(parameters)) return zc::none;
  zc::Vector<identity::SemanticTypeId> parameterTypes(parameters.size);
  zc::Vector<TypeKeyPattern> parameterPatterns(parameters.size);
  for (const auto parameter : tree.list(parameters)) {
    auto built = build(parameter);
    if (built == zc::none) return zc::none;
    ZC_IF_SOME(value, built) {
      parameterTypes.add(value.type);
      parameterPatterns.add(zc::mv(value.pattern));
    }
  }
  auto success = build(ast::NodeId(syntax.payload.words[ast::kFunctionTypeExprRetTyWord]));
  if (success == zc::none) return zc::none;
  zc::Maybe<identity::SemanticTypeId> raisesType;
  zc::Maybe<TypeKeyPattern> raisesPattern;
  const ast::NodeId raisesNode(syntax.payload.words[ast::kFunctionTypeExprRaisesWord]);
  if (tree.contains(raisesNode)) {
    auto raises = build(raisesNode);
    if (raises == zc::none) return zc::none;
    ZC_IF_SOME(value, raises) {
      raisesType = value.type;
      raisesPattern = zc::mv(value.pattern);
    }
  }
  ZC_IF_SOME(successValue, success) {
    return intern(
        type::semantic::TypeData(type::semantic::FunctionTypeData{
            zc::mv(parameterTypes), successValue.type, zc::mv(raisesType)}),
        TypeKeyPattern::function(PatternFunctionType{
            zc::mv(parameterPatterns), zc::mv(successValue.pattern), zc::mv(raisesPattern)}));
  }
  return zc::none;
}

// Applies RFC 0005 canonical union/intersection member canonicalization to an
// already-built member set: absorb the identity element (Never in a union,
// Any in an intersection), collapse to the annihilator (Any in a union, Never
// in an intersection), sort and deduplicate members by canonical key bytes,
// flatten aliases to sets of the same kind, and reduce empty and singleton sets.
//
// Both keys describe the same members. An alias expands to an interned set
// with proper members, so flattening takes one pass over its children.
zc::Maybe<BuiltSourceType> SourceTypeBuilder::canonicalizeSet(zc::Vector<BuiltSetMember>&& members,
                                                              bool isUnion) {
  const auto identityKind = isUnion ? PrimitiveKind::Never : PrimitiveKind::Any;
  const auto annihilatorKind = isUnion ? PrimitiveKind::Any : PrimitiveKind::Never;
  zc::Vector<BuiltSetMember> retained(members.size());
  bool containsAlias = false;
  for (auto& member : members) {
    containsAlias |= member.value.containsAlias;
    auto lookup = semanticTypes.get(member.value.type);
    if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
    const auto& data = lookup.get<type::SemanticTypeLookup>().data();
    if (data.is<type::semantic::PrimitiveTypeData>()) {
      const auto kind = data.get<type::semantic::PrimitiveTypeData>().kind;
      // The annihilator swallows the whole set (T | Any is Any, T & Never is
      // Never); the identity element drops out (T | Never is T, T & Any is T).
      if (kind == annihilatorKind) return buildPrimitiveType(annihilatorKind);
      if (kind == identityKind) continue;
    }
    zc::ArrayPtr<const identity::SemanticTypeId> nested;
    if (member.value.containsAlias && isUnion && data.is<type::semantic::UnionTypeData>()) {
      nested = data.get<type::semantic::UnionTypeData>().alternatives.asPtr();
    } else if (member.value.containsAlias && !isUnion &&
               data.is<type::semantic::IntersectionTypeData>()) {
      nested = data.get<type::semantic::IntersectionTypeData>().conjuncts.asPtr();
    } else {
      retained.add(zc::mv(member));
      continue;
    }
    for (const auto type : nested) {
      auto pattern = patternForSemanticType(type);
      if (pattern == zc::none) return zc::none;
      auto wrapped = wrapMember(BuiltSourceType{type, zc::mv(ZC_ASSERT_NONNULL(pattern))});
      if (wrapped == zc::none) return zc::none;
      retained.add(zc::mv(ZC_ASSERT_NONNULL(wrapped)));
    }
  }
  basic::stableSort(retained.asPtr(), [](const auto& left, const auto& right) {
    return lessBytes(left.key.asPtr(), right.key.asPtr());
  });
  zc::Vector<BuiltSetMember> unique(retained.size());
  for (auto& member : retained) {
    if (unique.size() != 0 && sameBytes(unique.back().key.asPtr(), member.key.asPtr())) {
      continue;
    }
    unique.add(zc::mv(member));
  }
  if (unique.size() == 0) return buildPrimitiveType(identityKind);
  if (unique.size() == 1) return zc::mv(unique[0].value);
  zc::Vector<identity::SemanticTypeId> types(unique.size());
  zc::Vector<TypeKeyPattern> patterns(unique.size());
  for (auto& member : unique) {
    types.add(member.value.type);
    patterns.add(zc::mv(member.value.pattern));
  }
  auto sorted = sortSetPatterns(zc::mv(patterns), identities);
  if (sorted == zc::none) return zc::none;
  auto result =
      isUnion
          ? intern(type::semantic::TypeData(type::semantic::UnionTypeData{zc::mv(types)}),
                   TypeKeyPattern::unionOf(zc::mv(ZC_ASSERT_NONNULL(sorted))))
          : intern(type::semantic::TypeData(type::semantic::IntersectionTypeData{zc::mv(types)}),
                   TypeKeyPattern::intersection(zc::mv(ZC_ASSERT_NONNULL(sorted))));
  ZC_IF_SOME(value, result) { value.containsAlias = containsAlias; }
  return result;
}

zc::Maybe<zc::Vector<TypeKeyPattern>> sortSetPatterns(zc::Vector<TypeKeyPattern>&& patterns,
                                                      const CheckerIdentityAuthority& identities) {
  struct KeyedPattern final {
    TypeKeyPattern pattern;
    TypeKeyPatternKey key;
  };
  zc::Vector<KeyedPattern> orderedPatterns(patterns.size());
  for (auto& pattern : patterns) {
    // Pattern keys inline their children and have their own canonical order.
    auto key = SignatureFactsCanonicalCodec::makeTypeKeyPatternKey(pattern, identities);
    if (key == zc::none) return zc::none;
    orderedPatterns.add(KeyedPattern{zc::mv(pattern), zc::mv(ZC_ASSERT_NONNULL(key))});
  }
  basic::stableSort(orderedPatterns.asPtr(), [](const auto& left, const auto& right) {
    return lessBytes(left.key.bytes(), right.key.bytes());
  });
  zc::Vector<TypeKeyPattern> sorted(orderedPatterns.size());
  for (auto& entry : orderedPatterns) { sorted.add(zc::mv(entry.pattern)); }
  return zc::mv(sorted);
}

zc::Maybe<BuiltSourceType> SourceTypeBuilder::buildPrimitiveType(PrimitiveKind kind) {
  return intern(type::semantic::TypeData(type::semantic::PrimitiveTypeData{kind}),
                TypeKeyPattern::primitive(kind));
}

zc::Maybe<SourceTypeBuilder::BuiltSetMember> SourceTypeBuilder::wrapMember(
    BuiltSourceType&& value) {
  auto lookup = semanticTypes.get(value.type);
  if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
  return BuiltSetMember{
      zc::mv(value), zc::heapArray<uint8_t>(lookup.get<type::SemanticTypeLookup>().key().bytes())};
}

zc::Maybe<SourceTypeBuilder::BuiltSetMember> SourceTypeBuilder::buildSetMember(ast::NodeId node) {
  auto built = build(node);
  ZC_IF_SOME(value, built) { return wrapMember(zc::mv(value)); }
  return zc::none;
}

zc::Maybe<BuiltSourceType> SourceTypeBuilder::buildSet(ast::NodeList nodes, bool isUnion) {
  const auto& tree = boundModule.tree();
  if (!tree.contains(nodes)) return zc::none;
  zc::Vector<BuiltSetMember> members(nodes.size);
  for (const auto node : tree.list(nodes)) {
    auto member = buildSetMember(node);
    if (member == zc::none) return zc::none;
    ZC_IF_SOME(value, member) { members.add(zc::mv(value)); }
  }
  return canonicalizeSet(zc::mv(members), isUnion);
}

zc::Maybe<BuiltSourceType> SourceTypeBuilder::buildObject(const ast::Node& syntax) {
  const auto& tree = boundModule.tree();
  const ast::NodeList members{syntax.payload.words[ast::kObjectTypeExprMembersFirstWord],
                              syntax.payload.words[ast::kObjectTypeExprMembersSizeWord]};
  if (!tree.contains(members)) return zc::none;
  struct BuiltField final {
    type::semantic::ObjectFieldData data;
    PatternObjectField pattern;
    zc::Array<uint8_t> key;
  };
  zc::Vector<BuiltField> fields(members.size);
  for (const auto member : tree.list(members)) {
    if (!tree.contains(member)) return zc::none;
    const auto& fieldSyntax = tree.node(member);
    if (fieldSyntax.kind != ast::SyntaxKind::ObjectTypeMember) return zc::none;
    auto name = identity::SemanticIdentifier::fromSource(
        tree.ident(ast::IdentId(fieldSyntax.payload.words[ast::kObjectTypeMemberNameWord])));
    auto fieldType = build(ast::NodeId(fieldSyntax.payload.words[ast::kObjectTypeMemberTyWord]));
    if (name == zc::none || fieldType == zc::none) return zc::none;
    const auto mutability = fieldSyntax.payload.words[ast::kObjectTypeMemberIsMutWord] != 0
                                ? Mutability::Mutable
                                : Mutability::Const;
    const auto presence = fieldSyntax.payload.words[ast::kObjectTypeMemberIsOptionalWord] != 0
                              ? FieldPresence::Optional
                              : FieldPresence::Required;
    ZC_IF_SOME(identifier, name) {
      ZC_IF_SOME(value, fieldType) {
        identity::CanonicalEncoder encoder;
        identifier.encode(encoder);
        fields.add(BuiltField{
            type::semantic::ObjectFieldData{identifier.clone(), value.type, mutability, presence},
            PatternObjectField{zc::mv(identifier), zc::mv(value.pattern), mutability, presence},
            encoder.finish()});
      }
    }
  }
  basic::stableSort(fields.asPtr(), [](const auto& left, const auto& right) {
    return lessBytes(left.key.asPtr(), right.key.asPtr());
  });
  for (size_t index = 1; index < fields.size(); ++index) {
    if (sameBytes(fields[index - 1].key.asPtr(), fields[index].key.asPtr())) return zc::none;
  }
  zc::Vector<type::semantic::ObjectFieldData> data(fields.size());
  zc::Vector<PatternObjectField> patterns(fields.size());
  for (auto& field : fields) {
    data.add(zc::mv(field.data));
    patterns.add(zc::mv(field.pattern));
  }
  return intern(type::semantic::TypeData(type::semantic::ObjectTypeData{zc::mv(data)}),
                TypeKeyPattern::object(zc::mv(patterns)));
}

zc::Maybe<BuiltSourceType> SourceTypeBuilder::buildOptional(const ast::Node& syntax) {
  // `T?` normalizes to the canonical union `T | Null` (RFC 0005). The shared
  // canonicalization path handles the degenerate cases (`Null?` collapses to
  // `Null`, `never?` collapses to `Null`, `any?` collapses to `Any`) and the
  // member ordering, so this builder only assembles the two members.
  auto inner = build(ast::NodeId(syntax.payload.words[ast::kOptionalTypeExprInnerWord]));
  if (inner == zc::none) return zc::none;
  auto nullMember = buildPrimitiveType(PrimitiveKind::Null);
  if (nullMember == zc::none) return zc::none;
  zc::Vector<BuiltSetMember> members(2);
  ZC_IF_SOME(value, inner) {
    auto wrapped = wrapMember(zc::mv(value));
    if (wrapped == zc::none) return zc::none;
    ZC_IF_SOME(member, wrapped) { members.add(zc::mv(member)); }
  }
  ZC_IF_SOME(value, nullMember) {
    auto wrapped = wrapMember(zc::mv(value));
    if (wrapped == zc::none) return zc::none;
    ZC_IF_SOME(member, wrapped) { members.add(zc::mv(member)); }
  }
  return canonicalizeSet(zc::mv(members), /*isUnion=*/true);
}

}  // namespace detail

}  // namespace zomlang::compiler::checker::signature
