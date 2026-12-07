#include "compiler/basic/io-utils.h"

#include "compiler/basic/string-escape.h"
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

ZC_TEST("JSON escaping preserves UTF-8 and emits four hex digits for controls") {
  ZC_EXPECT(escapeJsonString(""_zc) == ""_zc);
  ZC_EXPECT(escapeJsonString("\"\\\b\f\n\r\t\0\x01\x1f \xc3\xa9"_zc) ==
            "\\\"\\\\\\b\\f\\n\\r\\t\\u0000\\u0001\\u001f \xc3\xa9"_zc);
}

ZC_TEST("XML escaping emits one entity for each reserved character") {
  ZC_EXPECT(escapeXmlString(""_zc) == ""_zc);
  ZC_EXPECT(escapeXmlString("<x q=\"a&b\" s='t'>\xc3\xa9</x>"_zc) ==
            "&lt;x q=&quot;a&amp;b&quot; s=&apos;t&apos;&gt;\xc3\xa9&lt;/x&gt;"_zc);
  ZC_EXPECT(escapeXmlString("&lt;"_zc) == "&amp;lt;"_zc);
}

}  // namespace zomlang::compiler::basic
