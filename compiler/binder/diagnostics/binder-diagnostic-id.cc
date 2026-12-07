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

#include "compiler/binder/diagnostics/binder-diagnostic-id.h"

namespace zomlang::compiler::binder {
namespace {

using diagnostics::DiagID;

constexpr DiagID errorIds[] = {
#define BINDER_ERROR(Name) DiagID::Name,
#define BINDER_NOTE(Name)
#include "compiler/binder/binder-source-diagnostics.def"
#undef BINDER_NOTE
#undef BINDER_ERROR
};

constexpr DiagID noteIds[] = {
#define BINDER_ERROR(Name)
#define BINDER_NOTE(Name) DiagID::Name,
#include "compiler/binder/binder-source-diagnostics.def"
#undef BINDER_NOTE
#undef BINDER_ERROR
};

bool containsId(zc::ArrayPtr<const DiagID> values, DiagID diagnostic) noexcept {
  for (const auto value : values) {
    if (value == diagnostic) { return true; }
  }
  return false;
}

}  // namespace

zc::Maybe<BinderErrorId> BinderErrorId::fromDiagnosticId(DiagID diagnostic) noexcept {
  if (!containsId(zc::arrayPtr(errorIds), diagnostic)) { return zc::none; }
  return BinderErrorId(diagnostic);
}

DiagID BinderErrorId::diagnosticId() const noexcept { return value; }

zc::Maybe<BinderNoteId> BinderNoteId::fromDiagnosticId(DiagID diagnostic) noexcept {
  if (!containsId(zc::arrayPtr(noteIds), diagnostic)) { return zc::none; }
  return BinderNoteId(diagnostic);
}

DiagID BinderNoteId::diagnosticId() const noexcept { return value; }

}  // namespace zomlang::compiler::binder
