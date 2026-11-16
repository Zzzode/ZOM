// Copyright (c) 2026 Zode.Z. All rights reserved.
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
// See the License for the specific language governing permissions and
// limitations under the License.

#include "compiler/checker/facts/nominal-substitution.h"

#include "compiler/identity/key/definition-key.h"

namespace zomlang::compiler::checker::signature {

bool nominalTypeSubstitutions(const CheckerIdentityAuthority& identities,
                              identity::DefId definition,
                              const NominalSignature& nominalSignature,
                              const type::semantic::NominalTypeData& subject,
                              zc::Vector<type::semantic::TypeSubstitution>& output) {
  if (nominalSignature.genericParameters.size() != subject.arguments.size()) return false;
  auto ownerEntry = identities.definition(definition);
  if (ownerEntry == zc::none) return false;
  const auto& ownerKey = ZC_ASSERT_NONNULL(ownerEntry).key();
  for (size_t index = 0; index < nominalSignature.genericParameters.size(); ++index) {
    const auto& generic = nominalSignature.genericParameters[index];
    if (generic.index != index) return false;
    for (size_t previous = 0; previous < index; ++previous) {
      if (nominalSignature.genericParameters[previous].parameter == generic.parameter) {
        return false;
      }
    }
    auto parameter = identities.genericParameter(generic.parameter);
    if (parameter == zc::none) return false;
    ZC_IF_SOME(value, parameter) {
      const auto& record = value.record();
      auto owner = record.owner().definitionKey();
      if (record.kind() != identity::GenericParameterKind::Type || record.ordinal() != index ||
          owner == zc::none) {
        return false;
      }
      bool matchesOwner = false;
      ZC_IF_SOME(key, owner) { matchesOwner = key == ownerKey; }
      if (!matchesOwner) return false;
    }
    output.add(type::semantic::TypeSubstitution{generic.parameter.clone(),
                                                subject.arguments[index]});
  }
  return true;
}

}  // namespace zomlang::compiler::checker::signature
