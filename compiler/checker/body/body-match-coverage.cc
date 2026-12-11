// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/basic/sort.h"
#include "compiler/checker/body/body-checker-context.h"

namespace zomlang::compiler::checker::body::detail {

namespace {

struct Constructor final {
  checked::PatternConstructor kind;
  zc::Vector<identity::SemanticTypeId> fields;
  zc::Vector<identity::DefId> fieldDefinitions;
};

using PatternRow = zc::Vector<ast::NodeId>;
using PatternMatrix = zc::Vector<PatternRow>;

zc::Vector<identity::SemanticTypeId> copyTypes(zc::ArrayPtr<const identity::SemanticTypeId> types) {
  zc::Vector<identity::SemanticTypeId> result(types.size());
  for (const auto type : types) result.add(type);
  return result;
}

zc::Vector<Constructor> constructorsFor(const BodyCheckingInput& input,
                                        identity::SemanticTypeId type) {
  zc::Vector<Constructor> result;
  const auto data = lookupTypeData(input, type);
  if (data == zc::none) return result;
  const auto& value = ZC_ASSERT_NONNULL(data);
  if (value.is<type::semantic::PrimitiveTypeData>() &&
      value.get<type::semantic::PrimitiveTypeData>().kind == type::semantic::PrimitiveKind::Bool) {
    for (bool bit : {false, true}) {
      result.add(Constructor{checked::PatternConstructor(
                                 checked::LiteralPattern{checked::CanonicalLiteral::boolean(bit)}),
                             {},
                             {}});
    }
  } else if (value.is<type::semantic::TupleTypeData>()) {
    const auto& tuple = value.get<type::semantic::TupleTypeData>();
    result.add(Constructor{checked::PatternConstructor(
                               checked::TuplePattern{static_cast<uint32_t>(tuple.elements.size())}),
                           copyTypes(tuple.elements.asPtr()),
                           {}});
  } else if (value.is<type::semantic::NominalTypeData>()) {
    const auto& nominal = value.get<type::semantic::NominalTypeData>();
    const auto definition = input.identities.definition(nominal.definition);
    const auto signature = patternDefinitionSignature(input, nominal.definition);
    if (definition == zc::none || signature == zc::none ||
        !ZC_ASSERT_NONNULL(signature).payload.variant().is<signature::NominalSignature>()) {
      return result;
    }
    const auto kind = ZC_ASSERT_NONNULL(definition).record().kind();
    const auto& shape =
        ZC_ASSERT_NONNULL(signature).payload.variant().get<signature::NominalSignature>();
    if (kind == identity::DefinitionKind::Enum) {
      for (const auto variant : shape.variants) {
        const auto variantSignature = patternDefinitionSignature(input, variant);
        if (variantSignature == zc::none || !ZC_ASSERT_NONNULL(variantSignature)
                                                 .payload.variant()
                                                 .is<signature::EnumVariantSignature>()) {
          return {};
        }
        const auto& variantShape = ZC_ASSERT_NONNULL(variantSignature)
                                       .payload.variant()
                                       .get<signature::EnumVariantSignature>();
        auto payload = specializeEnumPatternPayload(input, nominal, variantShape);
        if (payload == zc::none) return {};
        result.add(Constructor{checked::PatternConstructor(checked::EnumVariantPattern{variant}),
                               zc::mv(ZC_ASSERT_NONNULL(payload)),
                               {}});
      }
      basic::stableSort(result.asPtr(), [&](const Constructor& left, const Constructor& right) {
        const auto leftVariant = left.kind.variant().get<checked::EnumVariantPattern>().variant;
        const auto rightVariant = right.kind.variant().get<checked::EnumVariantPattern>().variant;
        const auto leftKey = input.identities.definition(leftVariant);
        const auto rightKey = input.identities.definition(rightVariant);
        return leftKey != zc::none && rightKey != zc::none &&
               ZC_ASSERT_NONNULL(leftKey).key() < ZC_ASSERT_NONNULL(rightKey).key();
      });
    } else if (kind == identity::DefinitionKind::Struct) {
      zc::Vector<identity::SemanticTypeId> types;
      zc::Vector<identity::DefId> fields;
      for (const auto field : shape.fields) {
        const auto identity = input.identities.definition(field);
        if (identity == zc::none) return {};
        const auto info =
            nominalFieldShape(input, nominal, ZC_ASSERT_NONNULL(identity).record().name());
        if (info == zc::none) return {};
        fields.add(field);
        types.add(ZC_ASSERT_NONNULL(info).type);
      }
      result.add(
          Constructor{checked::PatternConstructor(checked::NominalPattern{nominal.definition}),
                      zc::mv(types), zc::mv(fields)});
    }
  }
  return result;
}

class PatternCoverage final {
public:
  PatternCoverage(const BodyCheckingInput& input,
                  zc::ArrayPtr<const checked::PatternFactMap::Entry> patterns,
                  zc::ArrayPtr<const checked::MemberFactMap::Entry> members)
      : input(input), patterns(patterns), members(members), tree(input.boundModule.tree()) {}

  bool covers(const PatternMatrix& rows,
              zc::ArrayPtr<const identity::SemanticTypeId> columns) const {
    if (rows.empty()) return false;
    if (columns.size() == 0) return true;
    // A column with no explicit tests contributes no constructor distinctions.
    // Removing it avoids enumerating irrelevant product fields and ensures that
    // wildcard rows do not cause recursive nominal types to expand indefinitely.
    bool explicitTest = false;
    for (const auto& row : rows) explicitTest |= !isCatchAll(row[0]);
    const auto rest = columns.slice(1);
    if (!explicitTest) return covers(specialize(rows, zc::none), rest);
    const auto constructors = constructorsFor(input, columns[0]);
    if (constructors.empty()) return covers(specialize(rows, zc::none), rest);
    for (const auto& constructor : constructors) {
      if (!coversConstructor(rows, constructor, rest)) return false;
    }
    return true;
  }

  bool coversConstructor(const PatternMatrix& rows, const Constructor& constructor,
                         zc::ArrayPtr<const identity::SemanticTypeId> rest) const {
    auto columns = copyTypes(constructor.fields.asPtr());
    for (const auto type : rest) columns.add(type);
    return covers(specialize(rows, constructor), columns.asPtr());
  }

private:
  bool isCatchAll(ast::NodeId pattern) const {
    if (!tree.contains(pattern)) return true;
    const auto kind = tree.node(pattern).kind;
    return kind == ast::SyntaxKind::WildcardPattern || kind == ast::SyntaxKind::IdentifierPattern;
  }

  bool matchesConstructor(ast::NodeId pattern, const Constructor& constructor) const {
    const auto entry = factEntry(patterns, pattern);
    if (entry == zc::none) return false;
    const auto& actual = ZC_ASSERT_NONNULL(entry).value.constructor.variant();
    const auto& expected = constructor.kind.variant();
    if (expected.is<checked::LiteralPattern>()) {
      return actual.is<checked::LiteralPattern>() &&
             actual.get<checked::LiteralPattern>().value.booleanValue() ==
                 expected.get<checked::LiteralPattern>().value.booleanValue();
    }
    if (expected.is<checked::EnumVariantPattern>()) {
      return actual.is<checked::EnumVariantPattern>() &&
             actual.get<checked::EnumVariantPattern>().variant ==
                 expected.get<checked::EnumVariantPattern>().variant;
    }
    if (expected.is<checked::TuplePattern>()) return actual.is<checked::TuplePattern>();
    return actual.is<checked::NominalPattern>() &&
           actual.get<checked::NominalPattern>().definition ==
               expected.get<checked::NominalPattern>().definition;
  }

  PatternRow fieldsOf(ast::NodeId pattern, const Constructor& constructor) const {
    const auto& syntax = tree.node(pattern);
    const auto& words = syntax.payload.words;
    PatternRow fields;
    if (syntax.kind == ast::SyntaxKind::TuplePattern) {
      const ast::NodeList nodes{words[ast::kTuplePatternPatsFirstWord],
                                words[ast::kTuplePatternPatsSizeWord]};
      for (const auto member : tree.list(nodes)) fields.add(member);
    } else if (syntax.kind == ast::SyntaxKind::EnumPattern) {
      const ast::NodeList nodes{words[ast::kEnumPatternArgsFirstWord],
                                words[ast::kEnumPatternArgsSizeWord]};
      for (const auto member : tree.list(nodes)) fields.add(member);
    } else if (syntax.kind == ast::SyntaxKind::StructPattern) {
      const ast::NodeList properties{words[ast::kStructPatternFieldsFirstWord],
                                     words[ast::kStructPatternFieldsSizeWord]};
      for (const auto field : constructor.fieldDefinitions) {
        ast::NodeId patternField;
        for (const auto property : tree.list(properties)) {
          const auto member = factEntry(members, property);
          if (member != zc::none && ZC_ASSERT_NONNULL(member).value.member == field) {
            patternField =
                ast::NodeId(tree.node(property).payload.words[ast::kPatternPropertyPatWord]);
            break;
          }
        }
        fields.add(patternField);
      }
    }
    return fields;
  }

  PatternMatrix specialize(const PatternMatrix& rows,
                           zc::Maybe<const Constructor&> constructor) const {
    PatternMatrix result;
    for (const auto& row : rows) {
      const bool any = isCatchAll(row[0]);
      PatternRow specialized;
      if (constructor == zc::none) {
        if (!any) continue;
      } else if (any) {
        specialized.resize(ZC_ASSERT_NONNULL(constructor).fields.size());
      } else {
        const auto& selected = ZC_ASSERT_NONNULL(constructor);
        if (!matchesConstructor(row[0], selected)) continue;
        specialized = fieldsOf(row[0], selected);
      }
      for (const auto pattern : row.asPtr().slice(1)) specialized.add(pattern);
      result.add(zc::mv(specialized));
    }
    return result;
  }

  const BodyCheckingInput& input;
  zc::ArrayPtr<const checked::PatternFactMap::Entry> patterns;
  zc::ArrayPtr<const checked::MemberFactMap::Entry> members;
  const ast::Tree& tree;
};

}  // namespace

CheckOutcome BodyCheckingContext::checkMatchCoverage(const BodyProductionSite& site,
                                                     identity::SemanticTypeId type,
                                                     uint32_t ownerOrdinal,
                                                     zc::ArrayPtr<const ast::NodeId> unguarded) {
  PatternMatrix rows;
  for (const auto node : unguarded) {
    PatternRow row;
    row.add(node);
    rows.add(zc::mv(row));
  }

  PatternCoverage coverage(input, patterns.asPtr(), members.asPtr());
  auto constructors = constructorsFor(input, type);
  zc::Vector<checked::PatternConstructor> covered;
  zc::Vector<checked::PatternConstructor> missing;
  const auto domain = constructors.empty() ? checked::ExhaustivenessDomain::OpenRequiresCatchAll
                                           : checked::ExhaustivenessDomain::Closed;
  if (constructors.empty()) {
    const identity::SemanticTypeId columns[] = {type};
    auto& output = coverage.covers(rows, zc::arrayPtr(columns, size_t{1})) ? covered : missing;
    output.add(checked::PatternConstructor(checked::WildcardPattern{}));
  }
  for (auto& constructor : constructors) {
    auto& output = coverage.coversConstructor(rows, constructor, {}) ? covered : missing;
    output.add(zc::mv(constructor.kind));
  }
  if (!missing.empty()) {
    return BodyCheckingResult(rejectNonExhaustiveMatch(site, ownerOrdinal, zc::mv(missing)));
  }
  exhaustiveness.add(checked::ExhaustivenessFactMap::Entry{
      site.node,
      checked::ExhaustivenessFact{site.node, type, domain, zc::mv(covered), {}, {}},
      {}});
  return {};
}

}  // namespace zomlang::compiler::checker::body::detail
