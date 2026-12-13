// Copyright (c) 2025 Zode.Z. All rights reserved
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

#include "compiler/basic/compiler-opts.h"
#include "compiler/driver/session/compiler-session.h"
#include "zc/core/string.h"

namespace zomlang::compiler::driver::session_test {

class RetainedPackageSession final {
public:
  RetainedPackageSession()
      : languageOptions(zc::heap<basic::LangOptions>()),
        compilerOptions(zc::heap<basic::CompilerOptions>()),
        sessionValue(createSession(*languageOptions, *compilerOptions)) {}
  RetainedPackageSession(RetainedPackageSession&&) noexcept = default;
  RetainedPackageSession& operator=(RetainedPackageSession&&) noexcept = default;
  ZC_DISALLOW_COPY(RetainedPackageSession);

  zc::Own<CompilerSession>& operator->() { return sessionValue; }
  CompilerSession& operator*() { return *sessionValue; }

private:
  static zc::Own<CompilerSession> createSession(const basic::LangOptions& languageOptions,
                                                const basic::CompilerOptions& compilerOptions) {
    identity::SemanticContextFactory contextFactory;
    return zc::heap<CompilerSession>(contextFactory, languageOptions, compilerOptions);
  }

  zc::Own<basic::LangOptions> languageOptions;
  zc::Own<basic::CompilerOptions> compilerOptions;
  zc::Own<CompilerSession> sessionValue;
};

RetainedPackageSession packageSession(zc::StringPtr mainSource, zc::StringPtr childSource = {},
                                      bool installCore = true);
const diagnostics::DiagnosticPolicyResult& finalizedDiagnostics(CompilerSession& session);
size_t diagnosticCount(CompilerSession& session, diagnostics::DiagID id);
size_t diagnosticSize(CompilerSession& session);

}  // namespace zomlang::compiler::driver::session_test
