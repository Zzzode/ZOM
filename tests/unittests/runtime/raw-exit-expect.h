// Copyright (c) 2026 Zode.Z. All rights reserved
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#ifndef ZOM_TESTS_UNITTESTS_RUNTIME_RAW_EXIT_EXPECT_H
#define ZOM_TESTS_UNITTESTS_RUNTIME_RAW_EXIT_EXPECT_H

#include <errno.h>
#include <stdint.h>
#include <sys/wait.h>
#include <unistd.h>

#include "runtime/freestanding-alloc.h"
#include "zc/core/exception.h"
#include "zc/core/io.h"
#include "zc/core/miniposix.h"
#include "zc/ztest/test.h"

namespace zomlang::runtime::testing {

// Forks a child, captures its stderr, and expects the raw panic exit status
// with exactly the supplied diagnostic message.
template <typename Fn>
void expectRawExitWithMessage(Fn&& fn, zc::StringPtr expectedMessage) {
  int pipeFds[2]{};
  ZC_SYSCALL(zc::miniposix::pipe(pipeFds));

  pid_t child;
  ZC_SYSCALL(child = fork());
  if (child == 0) {
    zc::resetCrashHandlers();
    zc::miniposix::close(pipeFds[0]);
    if (dup2(pipeFds[1], STDERR_FILENO) < 0) { _exit(127); }
    zc::miniposix::close(pipeFds[1]);
    fn();
    _exit(0);
  }

  zc::miniposix::close(pipeFds[1]);
  zc::VectorOutputStream stderrOutput;
  zc::byte buffer[256];
  for (;;) {
    zc::miniposix::ssize_t bytesRead = zc::miniposix::read(pipeFds[0], buffer, sizeof(buffer));
    if (bytesRead < 0 && errno == EINTR) continue;
    if (bytesRead <= 0) break;
    stderrOutput.write(zc::arrayPtr(buffer).first(static_cast<size_t>(bytesRead)));
  }
  zc::miniposix::close(pipeFds[0]);

  int status;
  ZC_SYSCALL(waitpid(child, &status, 0));
  const bool exited =
      WIFEXITED(status) && WEXITSTATUS(status) == ZOM_FREESTANDING_ALLOC_ABORT_EXIT_STATUS;
  ZC_EXPECT(exited);
  const auto actual = zc::str(stderrOutput.getArray().asChars());
  ZC_EXPECT(actual == zc::str(expectedMessage));
}

}  // namespace zomlang::runtime::testing

#endif  // ZOM_TESTS_UNITTESTS_RUNTIME_RAW_EXIT_EXPECT_H
