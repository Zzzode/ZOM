#include "compiler/basic/io-utils.h"

#include "zc/core/debug.h"
#include "zc/core/filesystem.h"
#include "zc/core/string.h"
#include "zc/core/time.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::basic {

ZC_TEST("FileOutputStream writes bytes at the start of an existing file") {
  auto directory = zc::newInMemoryDirectory(zc::nullClock());
  auto file = directory->createTemporary();
  file->writeAll("abcdefgh"_zc);

  FileOutputStream stream(file->clone());
  const zc::byte bytes[] = {0x00, 0xff, 0x7f};
  stream.write(zc::arrayPtr(bytes));

  const zc::byte expected[] = {0x00, 0xff, 0x7f, 'd', 'e', 'f', 'g', 'h'};
  ZC_EXPECT(file->readAllBytes().asPtr() == zc::arrayPtr(expected));
}

ZC_TEST("FileOutputStream advances by the number of bytes written") {
  auto directory = zc::newInMemoryDirectory(zc::nullClock());
  auto file = directory->createTemporary();
  {
    FileOutputStream stream(file->clone());
    stream.write("first"_zc.asBytes());
    stream.write({});
    stream.write("+second"_zc.asBytes());
    ZC_EXPECT(file->readAllText() == "first+second"_zc);
    stream.write("!"_zc.asBytes());
  }
  ZC_EXPECT(file->readAllText() == "first+second!"_zc);
}

}  // namespace zomlang::compiler::basic
