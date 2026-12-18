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

// D3a: prove SubprocessCommand::executableDescriptor execs exactly the object
// held open by the descriptor, not whatever the pathname resolves to at exec
// time. It uses real native binaries (true and false) as the
// helper fixtures, never a shell script, so the exec-by-fd semantics are
// unambiguous. This closes only the pathname-replacement half of the TOCTOU; the
// hash-equals-exec (in-place rewrite) guarantee is D3b in the IR/driver layer.
//
// Invalid or negative descriptors must fail as a spawn SystemError without
// resolving the supplied program pathname.

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>

#include "zc/core/filesystem.h"
#include "zc/core/io.h"
#include "zc/core/subprocess.h"
#include "zc/ztest/gtest.h"
#include "zc/ztest/test.h"

namespace zc {
namespace {

#if defined(__linux__) || defined(__APPLE__) || defined(__FreeBSD__) || defined(__NetBSD__) || \
    defined(__DragonFly__)

// Reads a whole host file into an owned byte array.
Array<byte> readHostFile(StringPtr absolutePath) {
  auto fs = newDiskFilesystem();
  return fs->getRoot().openFile(Path::parse(absolutePath.slice(1)))->readAllBytes();
}

TEST(SubprocessExecFd, ExecutesTheOpenedObjectNotThePathname) {
  // Replace the argument pathname after opening the native true executable.
  auto trueBytes = readHostFile("/usr/bin/true"_zc);
  auto falseBytes = readHostFile("/usr/bin/false"_zc);

  auto fs = newDiskFilesystem();
  char pattern[] = "/tmp/zom-subprocess-exec-fd-XXXXXX";
  ASSERT_TRUE(::mkdtemp(pattern) != nullptr);
  StringPtr base(pattern);
  auto directory = Path::parse(base.slice(1));
  ZC_DEFER((void)fs->getRoot().tryRemove(directory));
  auto dir = fs->getRoot().openSubdir(directory, WriteMode::MODIFY);
  auto helperPath = str(base, "/helper");
  Path helperRel = Path::parse("helper"_zc);
  const auto imageMode = WriteMode::CREATE | WriteMode::EXECUTABLE | WriteMode::PRIVATE;
  dir->openFile(helperRel, imageMode)->writeAll(trueBytes.asPtr());

  // Open the executable descriptor on the current (true) bytes.
#if defined(__linux__) && defined(O_PATH)
  constexpr int openMode = O_PATH;
#else
  constexpr int openMode = O_RDONLY;
#endif
  int fd = ::open(helperPath.cStr(), openMode | O_CLOEXEC);
  ASSERT_TRUE(fd >= 0);
  OwnFd openedImage(fd);

  // Move or remove the original name before installing false's distinct inode.
#if defined(__APPLE__)
  dir->transfer(Path("renamed"_zc), WriteMode::CREATE, helperRel, TransferMode::MOVE);
#else
  dir->remove(helperRel);
#endif
  dir->openFile(helperRel, imageMode)->writeAll(falseBytes.asPtr());

  SubprocessCommand command(helperPath);
  command.executableDescriptor(fd);
  SubprocessResult result = command.run();

  // The caller's descriptor must remain owned by the caller and still open after
  // run(): run() execs an internal duplicate, never the caller's descriptor.
  EXPECT_TRUE(::fcntl(fd, F_GETFD) >= 0);

  ASSERT_TRUE(result.spawned());
  EXPECT_TRUE(result.output().terminationKind == SubprocessTerminationKind::Exited);
  // 0 == ran the opened /bin/true; 1 would mean it ran the replaced /bin/false.
  EXPECT_EQ(result.output().code, 0);
}

#endif

TEST(SubprocessExecFd, CallerClonePathExecutesOpenedObjectAndIsCleanedUp) {
  auto trueBytes = readHostFile("/usr/bin/true"_zc);
  auto fs = newDiskFilesystem();
  char pattern[] = "/tmp/zom-subprocess-clone-path-XXXXXX";
  ASSERT_TRUE(::mkdtemp(pattern) != nullptr);
  StringPtr base(pattern);
  auto directory = Path::parse(base.slice(1));
  ZC_DEFER((void)fs->getRoot().tryRemove(directory));
  auto dir = fs->getRoot().openSubdir(directory, WriteMode::MODIFY);
  auto helperPath = str(base, "/helper");
  Path helperRel = Path::parse("helper"_zc);
  const auto imageMode = WriteMode::CREATE | WriteMode::EXECUTABLE | WriteMode::PRIVATE;
  dir->openFile(helperRel, imageMode)->writeAll(trueBytes.asPtr());
  const auto clonePath = str(base, "/driver.clone");

  int fd = ::open(helperPath.cStr(), O_RDONLY | O_CLOEXEC);
  ASSERT_TRUE(fd >= 0);
  OwnFd openedImage(fd);
  dir->remove(helperRel);

  SubprocessCommand command(helperPath);
  command.executableDescriptor(fd);
  command.executableClonePath(clonePath);
  SubprocessResult result = command.run();
  ASSERT_TRUE(result.spawned());
  EXPECT_TRUE(result.output().terminationKind == SubprocessTerminationKind::Exited);
  EXPECT_EQ(result.output().code, 0);
  EXPECT_FALSE(dir->exists(Path("driver.clone"_zc)));
}

#if defined(__APPLE__)
TEST(SubprocessExecFd, ExistingClonePathFailsClosedWithoutRemovingIt) {
  auto trueBytes = readHostFile("/usr/bin/true"_zc);
  auto fs = newDiskFilesystem();
  char pattern[] = "/tmp/zom-subprocess-clone-exists-XXXXXX";
  ASSERT_TRUE(::mkdtemp(pattern) != nullptr);
  StringPtr base(pattern);
  auto directory = Path::parse(base.slice(1));
  ZC_DEFER((void)fs->getRoot().tryRemove(directory));
  auto dir = fs->getRoot().openSubdir(directory, WriteMode::MODIFY);
  auto helperPath = str(base, "/helper");
  Path helperRel = Path::parse("helper"_zc);
  const auto imageMode = WriteMode::CREATE | WriteMode::EXECUTABLE | WriteMode::PRIVATE;
  dir->openFile(helperRel, imageMode)->writeAll(trueBytes.asPtr());
  const auto clonePath = str(base, "/driver.clone");
  dir->openFile(Path("driver.clone"_zc), WriteMode::CREATE | WriteMode::PRIVATE)
      ->writeAll("sentinel"_zc);

  int fd = ::open(helperPath.cStr(), O_RDONLY | O_CLOEXEC);
  ASSERT_TRUE(fd >= 0);
  OwnFd openedImage(fd);

  SubprocessCommand command(helperPath);
  command.executableDescriptor(fd);
  command.executableClonePath(clonePath);
  SubprocessResult result = command.run();
  ASSERT_FALSE(result.spawned());
  EXPECT_TRUE(result.spawnFailure() == SubprocessSpawnFailure::SystemError);
  EXPECT_EQ(result.spawnErrno(), EEXIST);
  EXPECT_EQ(dir->openFile(Path("driver.clone"_zc))->readAllText(), "sentinel"_zc);
}
#endif

TEST(SubprocessExecFd, InvalidDescriptorFailsClosed) {
  // A positive descriptor that is not a valid open file must fail closed as a
  // spawn SystemError (the private F_DUPFD_CLOEXEC duplication fails with EBADF),
  // never falling back to a pathname exec of /bin/true. Obtain a real descriptor
  // and close it, so the number is guaranteed invalid rather than a magic value
  // that could, in an extreme environment, happen to be an open fd.
  int fd = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
  ASSERT_TRUE(fd >= 0);
  ::close(fd);

  SubprocessCommand command("/bin/true");
  command.executableDescriptor(fd);  // now-closed, definitely invalid
  SubprocessResult result = command.run();
  ASSERT_FALSE(result.spawned());
  EXPECT_TRUE(result.spawnFailure() == SubprocessSpawnFailure::SystemError);
  EXPECT_EQ(result.spawnErrno(), EBADF);
}

TEST(SubprocessExecFd, NegativeDescriptorFailsClosed) {
  // A negative descriptor is never a valid open object. run() must fail closed as
  // a spawn SystemError and must NOT silently fall back to resolving the program
  // pathname (which would run /bin/true and report spawned() == true, code 0).
  SubprocessCommand command("/bin/true");
  command.executableDescriptor(-1);
  SubprocessResult result = command.run();
  ASSERT_FALSE(result.spawned());
  EXPECT_TRUE(result.spawnFailure() == SubprocessSpawnFailure::SystemError);
  EXPECT_EQ(result.spawnErrno(), EBADF);
}

}  // namespace
}  // namespace zc
