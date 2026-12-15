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

#include <cstdlib>
#if !defined(_WIN32)
#include <unistd.h>
#endif

#include "zc/core/common.h"
#include "zc/core/debug.h"
#include "zc/core/exception.h"
#include "zc/core/filesystem.h"
#include "zc/core/string.h"
#include "zc/core/subprocess.h"

namespace {

void expectExit(zc::SubprocessCommand& command, int code) {
  const auto result = command.run();
  ZC_REQUIRE(result.spawned(), result.spawnErrno());
  const auto& output = result.output();
  ZC_REQUIRE(output.terminationKind == zc::SubprocessTerminationKind::Exited && output.code == code,
             code, output.code, output.capturedStdout.asChars(), output.capturedStderr.asChars());
}

zc::SubprocessCommand packageCommand(zc::StringPtr zomc, zc::StringPtr manifest,
                                     zc::StringPtr temporary, zc::StringPtr action) {
  auto command = zc::SubprocessCommand(zomc);
  command.arg(action)
      .arg("--manifest-path"_zc)
      .arg(manifest)
      .arg("--package"_zc)
      .arg("task_spawn_consumer"_zc)
      .arg("--bin"_zc)
      .arg("task_spawn_consumer"_zc)
      .env("TMPDIR"_zc, temporary);
  return command;
}

uint32_t readWord(zc::ArrayPtr<const zc::byte> bytes, size_t offset) {
  return static_cast<uint32_t>(bytes[offset]) | (static_cast<uint32_t>(bytes[offset + 1]) << 8) |
         (static_cast<uint32_t>(bytes[offset + 2]) << 16) |
         (static_cast<uint32_t>(bytes[offset + 3]) << 24);
}

void checkObject(const zc::Filesystem& filesystem, zc::StringPtr readobj, zc::StringPtr artifact,
                 bool macho) {
  auto inspect = zc::SubprocessCommand(readobj);
  inspect.arg("--file-header"_zc).arg("--sections"_zc).arg(artifact);
  expectExit(inspect, 0);
  const auto data =
      filesystem.getRoot().openFile(zc::Path::parse(artifact.slice(1)))->readAllBytes();
  const auto bytes = data.asPtr();
  ZC_REQUIRE(bytes.size() >= 64);
  if (macho) {
    ZC_REQUIRE(readWord(bytes, 0) == 0xfeedfacf && readWord(bytes, 4) == 0x0100000c &&
                   readWord(bytes, 12) == 1,
               "expected an AArch64 MH_OBJECT");
  } else {
    ZC_REQUIRE(readWord(bytes, 0) == 0x464c457f && bytes[4] == 2 && bytes[5] == 1 &&
                   readWord(bytes, 16) == 0x00b70001,
               "expected an AArch64 ELF64 ET_REL");
  }
}

}  // namespace

int main(int argc, char* argv[]) {
  ZC_REQUIRE(argc == 9);
  const zc::StringPtr zomc = argv[1];
  const zc::StringPtr manifest = argv[2];
  const zc::StringPtr cmake = argv[3];
  const zc::StringPtr build = argv[4];
  const zc::StringPtr bindir = argv[5];
  const zc::StringPtr libdir = argv[6];
  const zc::StringPtr executableName = argv[7];
  const zc::StringPtr readobj = argv[8];
  auto filesystem = zc::newDiskFilesystem();
  char temporary[] = "/tmp/zom-native-backend-test-XXXXXX";
  ZC_REQUIRE(mkdtemp(temporary) != nullptr);
  const zc::StringPtr scratch(temporary);
  const auto scratchPath = zc::Path::parse(scratch.slice(1));
  ZC_DEFER((void)filesystem->getRoot().tryRemove(scratchPath));
  auto scratchDirectory = filesystem->getRoot().openSubdir(scratchPath, zc::WriteMode::MODIFY);

  for (const auto level : {"0"_zc, "2"_zc}) {
    auto run = packageCommand(zomc, manifest, scratch, "run"_zc);
    run.arg("-O"_zc).arg(level);
    expectExit(run, 42);
    ZC_REQUIRE(scratchDirectory->listNames().size() == 0);
  }

  for (const bool macho : {false, true}) {
    auto artifact = zc::str(scratch, macho ? "/arm64-macho.o" : "/arm64-elf.o");
    const auto target = macho ? "aarch64-apple-darwin"_zc : "aarch64-unknown-linux-gnu"_zc;
    auto compile = packageCommand(zomc, manifest, scratch, "compile"_zc);
    compile.arg("--target"_zc)
        .arg(target)
        .arg("--emit"_zc)
        .arg("binary"_zc)
        .arg("-o"_zc)
        .arg(artifact);
    expectExit(compile, 0);
    checkObject(*filesystem, readobj, artifact, macho);
  }

  auto prefix = zc::str(scratch, "/install");
  auto install = zc::SubprocessCommand(cmake);
  install.arg("--install"_zc).arg(build).arg("--prefix"_zc).arg(prefix);
  expectExit(install, 0);
  auto installed = zc::str(prefix, "/", bindir, "/", executableName);
  auto run = packageCommand(installed, manifest, scratch, "run"_zc);
  run.arg("-O"_zc).arg("2"_zc);
  expectExit(run, 42);
  ZC_REQUIRE(scratchDirectory->listNames().size() == 3);

  // Enter the run transaction, fail its runtime asset lookup, and leave no run directory.
  auto archive = zc::str("install/", libdir, "/zom/runtime/libruntime.a");
  ZC_REQUIRE(scratchDirectory->tryRemove(zc::Path::parse(archive)));
  auto fail = packageCommand(installed, manifest, scratch, "run"_zc);
  expectExit(fail, 1);
  ZC_REQUIRE(scratchDirectory->listNames().size() == 3);
}
