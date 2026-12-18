// Copyright (c) 2013-2014 Sandstorm Development Group, Inc. and contributors
// Licensed under the MIT License:
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
// THE SOFTWARE.

#include "zc/core/subprocess.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <unistd.h>

#include "zc/core/io.h"
#include "zc/core/string.h"
#include "zc/ztest/gtest.h"
#include "zc/ztest/test.h"

namespace zc {
namespace {

// Decode a captured byte array into a StringPtr for text comparison.
String capturedText(const Array<byte>& bytes) {
  return heapString(reinterpret_cast<const char*>(bytes.begin()), bytes.size());
}

TEST(Subprocess, TrueExitsZero) {
  SubprocessCommand command("/usr/bin/true");
  SubprocessResult result = command.run();
  ASSERT_TRUE(result.spawned());
  EXPECT_TRUE(result.output().succeeded());
  EXPECT_TRUE(result.output().terminationKind == SubprocessTerminationKind::Exited);
  EXPECT_EQ(result.output().code, 0);
}

TEST(Subprocess, FalseExitsNonZero) {
  SubprocessCommand command("/usr/bin/false");
  SubprocessResult result = command.run();
  ASSERT_TRUE(result.spawned());
  EXPECT_FALSE(result.output().succeeded());
  EXPECT_TRUE(result.output().terminationKind == SubprocessTerminationKind::Exited);
  EXPECT_EQ(result.output().code, 1);
}

TEST(Subprocess, CapturesStdout) {
  SubprocessCommand command("/bin/echo");
  command.arg("hello").arg("world");
  SubprocessResult result = command.run();
  ASSERT_TRUE(result.spawned());
  EXPECT_TRUE(result.output().succeeded());
  EXPECT_STREQ(capturedText(result.output().capturedStdout).cStr(), "hello world\n");
  EXPECT_FALSE(result.output().stdoutTruncated);
}

TEST(Subprocess, ArgvFidelityNoSplittingNoGlobNoExpansion) {
  // Every argument must reach the child verbatim: embedded spaces stay one
  // argument, glob metacharacters are not expanded, and $VAR is not substituted.
  // `printf %s\n` echoes each argument on its own line, so we can assert the
  // exact argv the child observed.
  SubprocessCommand command("/usr/bin/printf");
  command.arg("%s\n")
      .arg("one two three")  // spaces do not split
      .arg("*")              // glob is not expanded
      .arg("$HOME")          // variable is not expanded
      .arg("a\tb");          // tab survives
  SubprocessResult result = command.run();
  ASSERT_TRUE(result.spawned());
  ASSERT_TRUE(result.output().succeeded());
  EXPECT_STREQ(capturedText(result.output().capturedStdout).cStr(),
               "one two three\n*\n$HOME\na\tb\n");
}

TEST(Subprocess, EmptyEnvPolicyDropsInheritedVariables) {
  // Under the Empty policy the child sees only the explicit allow-list. `env`
  // with no arguments prints the child's environment; it must contain exactly
  // the one variable we added.
  SubprocessCommand command("/usr/bin/env");
  command.envPolicy(SubprocessEnvPolicy::Empty).env("ZOM_ONLY", "present");
  SubprocessResult result = command.run();
  ASSERT_TRUE(result.spawned());
  ASSERT_TRUE(result.output().succeeded());
  EXPECT_STREQ(capturedText(result.output().capturedStdout).cStr(), "ZOM_ONLY=present\n");
}

TEST(Subprocess, WorkingDirectoryApplies) {
  SubprocessCommand command("/bin/pwd");
  command.cwd("/tmp");
  SubprocessResult result = command.run();
  ASSERT_TRUE(result.spawned());
  ASSERT_TRUE(result.output().succeeded());
  // On some hosts /tmp is a symlink; accept either the literal or a suffix.
  String out = capturedText(result.output().capturedStdout);
  EXPECT_TRUE(out == "/tmp\n"_zc || out.endsWith("/tmp\n"));
}

TEST(Subprocess, MissingProgramReportsProgramNotFound) {
  SubprocessCommand command("/nonexistent/zom-no-such-binary");
  SubprocessResult result = command.run();
  ASSERT_FALSE(result.spawned());
  EXPECT_TRUE(result.spawnFailure() == SubprocessSpawnFailure::ProgramNotFound);
}

TEST(Subprocess, NonExecutableFileReportsPermissionDenied) {
  // mkstemp creates a regular file with no execute permission.
  char fixturePath[] = "/tmp/zom-subprocess-permission-XXXXXX";
  OwnFd fixture = ZC_SYSCALL_FD(::mkstemp(fixturePath));
  ZC_DEFER(ZC_SYSCALL(::unlink(fixturePath)));
  fixture = nullptr;

  SubprocessCommand command(fixturePath);
  SubprocessResult result = command.run();
  ASSERT_FALSE(result.spawned());
  EXPECT_TRUE(result.spawnFailure() == SubprocessSpawnFailure::PermissionDenied);
  EXPECT_EQ(result.spawnErrno(), EACCES);
}

TEST(Subprocess, SignalTerminationReportsSignaled) {
  // A child that terminates via a signal must report the Signaled kind and carry
  // the signal number. `sh -c 'kill -TERM $$'` sends SIGTERM to itself.
  SubprocessCommand command("/bin/sh");
  command.arg("-c").arg("kill -TERM $$");
  SubprocessResult result = command.run();
  ASSERT_TRUE(result.spawned());
  EXPECT_TRUE(result.output().terminationKind == SubprocessTerminationKind::Signaled);
  EXPECT_EQ(result.output().signal, SIGTERM);
  EXPECT_FALSE(result.output().succeeded());
}

TEST(Subprocess, CaptureLimitTruncatesButPreservesExitStatus) {
  // A child that writes a bounded amount larger than the cap must be truncated to
  // the cap AND still report its own clean exit: the cap drains-and-discards the
  // overflow rather than closing the pipe, so it never turns a valid child into a
  // signalled one. `yes` piped through `head` writes a large but finite stream
  // and exits 0.
  SubprocessCommand command("/bin/sh");
  command.arg("-c").arg("yes ABCDEFGH | head -c 100000");
  command.captureLimit(16);
  SubprocessResult result = command.run();
  ASSERT_TRUE(result.spawned());
  EXPECT_TRUE(result.output().stdoutTruncated);
  EXPECT_EQ(result.output().capturedStdout.size(), 16u);
  // The capture cap must not have signalled the child; it exited normally.
  EXPECT_TRUE(result.output().terminationKind == SubprocessTerminationKind::Exited);
  EXPECT_EQ(result.output().code, 0);
}

TEST(Subprocess, InheritOutputForwardsLargeDualStreamsWithoutCaptureLimit) {
  char outPath[] = "/tmp/zom-subprocess-inherit-out-XXXXXX";
  char errPath[] = "/tmp/zom-subprocess-inherit-err-XXXXXX";
  OwnFd outFd = ZC_SYSCALL_FD(::mkstemp(outPath));
  ZC_DEFER((void)::unlink(outPath));
  OwnFd errFd = ZC_SYSCALL_FD(::mkstemp(errPath));
  ZC_DEFER((void)::unlink(errPath));

  OwnFd savedOut(ZC_SYSCALL_FD(::fcntl(STDOUT_FILENO, F_DUPFD_CLOEXEC, 3)));
  OwnFd savedErr(ZC_SYSCALL_FD(::fcntl(STDERR_FILENO, F_DUPFD_CLOEXEC, 3)));
  auto restore = [&]() {
    (void)::dup2(savedOut, STDOUT_FILENO);
    (void)::dup2(savedErr, STDERR_FILENO);
  };
  ZC_DEFER(restore());
  ASSERT_TRUE(::dup2(outFd, STDOUT_FILENO) >= 0);
  ASSERT_TRUE(::dup2(errFd, STDERR_FILENO) >= 0);

  SubprocessCommand command("/bin/sh");
  command.arg("-c").arg(
      "i=0; while [ $i -lt 16400 ]; do "
      "printf 'AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA'; "
      "printf 'BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB' >&2; "
      "i=$((i+1)); done; exit 37");
  command.captureLimit(16);
  command.inheritOutput();
  SubprocessResult result = command.run();
  restore();

  ASSERT_TRUE(result.spawned());
  EXPECT_TRUE(result.output().terminationKind == SubprocessTerminationKind::Exited);
  EXPECT_EQ(result.output().code, 37);
  EXPECT_EQ(result.output().capturedStdout.size(), 0u);
  EXPECT_EQ(result.output().capturedStderr.size(), 0u);
  EXPECT_FALSE(result.output().stdoutTruncated);
  EXPECT_FALSE(result.output().stderrTruncated);

  constexpr size_t kExpected = 16400u * 64u;
  auto verify = [](int fd, byte expected) -> bool {
    if (::lseek(fd, 0, SEEK_SET) < 0) { return false; }
    byte buffer[4096];
    size_t total = 0;
    while (true) {
      ssize_t count = ::read(fd, buffer, sizeof(buffer));
      if (count < 0) {
        if (errno == EINTR) { continue; }
        return false;
      }
      if (count == 0) { break; }
      for (ssize_t i = 0; i < count; ++i) {
        if (buffer[i] != expected) { return false; }
      }
      total += static_cast<size_t>(count);
    }
    return total == kExpected;
  };
  EXPECT_TRUE(verify(outFd, static_cast<byte>('A')));
  EXPECT_TRUE(verify(errFd, static_cast<byte>('B')));
}

TEST(Subprocess, InheritEnvPolicyAppliesOverride) {
  // Under Inherit, env() must override a matching variable and add a new one, on
  // top of the inherited environment. `PATH` is inherited (present); ZOM_NEW is
  // new. `sh -c 'printf ...'` reads them from the child environment.
  SubprocessCommand command("/bin/sh");
  command.arg("-c").arg("printf '%s\\n%s\\n' \"$ZOM_NEW\" \"$ZOM_OVERRIDE\"");
  command.envPolicy(SubprocessEnvPolicy::Inherit)
      .env("ZOM_NEW", "added")
      .env("ZOM_OVERRIDE", "overridden");
  SubprocessResult result = command.run();
  ASSERT_TRUE(result.spawned());
  ASSERT_TRUE(result.output().succeeded());
  EXPECT_STREQ(capturedText(result.output().capturedStdout).cStr(), "added\noverridden\n");
}

TEST(Subprocess, InteriorNulInArgumentFailsClosed) {
  // An argument with an interior NUL would silently truncate at the C-string
  // boundary; the spawn must fail closed rather than pass a truncated argument.
  SubprocessCommand command("/bin/echo");
  command.arg(zc::heapString("a\0b", 3));
  SubprocessResult result = command.run();
  ASSERT_FALSE(result.spawned());
  EXPECT_TRUE(result.spawnFailure() == SubprocessSpawnFailure::SystemError);
}

}  // namespace
}  // namespace zc
