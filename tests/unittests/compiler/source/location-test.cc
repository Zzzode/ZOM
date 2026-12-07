#include "compiler/source/location.h"

#include "compiler/source/manager.h"
#include "zc/core/io.h"
#include "zc/ztest/test.h"

namespace zomlang {
namespace compiler {
namespace source {

ZC_TEST("SourceLocation InvalidLocation") {
  zomlang::compiler::source::SourceLoc loc;
  ZC_EXPECT(loc.isInvalid());
  ZC_EXPECT(loc.getAdvancedLoc(1).isInvalid());
}

ZC_TEST("SourceLocation formats physical coordinates and remembers the last buffer") {
  SourceManager manager;
  const auto first = manager.addMemBufferCopy("one\nsecond"_zcb, "first.zom"_zc);
  const auto second = manager.addMemBufferCopy("third"_zcb, "other.zom"_zc);
  const auto loc = manager.getLocForOffset(first, 5);
  const auto next = manager.getLocForOffset(first, 6);
  const auto other = manager.getLocForBufferStart(second);
  uint64_t lastBufferId = 0;

  const auto firstText = zc::str("SourceLoc(first.zom:2:2 @ 0x",
                                 zc::hex(reinterpret_cast<uintptr_t>(loc.getOpaqueValue())), ")");
  ZC_EXPECT(loc.toString(manager, lastBufferId) == firstText);
  ZC_EXPECT(lastBufferId == static_cast<uint64_t>(first));
  ZC_EXPECT(next.toString(manager, lastBufferId) ==
            zc::str("SourceLoc(line:2:3 @ 0x",
                    zc::hex(reinterpret_cast<uintptr_t>(next.getOpaqueValue())), ")"));
  ZC_EXPECT(other.toString(manager, lastBufferId) ==
            zc::str("SourceLoc(other.zom:1:1 @ 0x",
                    zc::hex(reinterpret_cast<uintptr_t>(other.getOpaqueValue())), ")"));
  ZC_EXPECT(lastBufferId == static_cast<uint64_t>(second));

  zc::VectorOutputStream output;
  loc.print(output, manager);
  ZC_EXPECT(output.getArray() == firstText.asBytes());
}

ZC_TEST("SourceLocation ToStringInvalid") {
  zomlang::compiler::source::SourceLoc loc;
  zomlang::compiler::source::SourceManager sm;
  uint64_t lastBufferId = 0;

  zc::String result = loc.toString(sm, lastBufferId);
  ZC_EXPECT(result == "SourceLoc(invalid)"_zc);
  ZC_EXPECT(lastBufferId == 0);
}

ZC_TEST("SourceLocation SourceRangeInvalid") {
  SourceManager manager;
  SourceRange range;
  ZC_EXPECT(range.isInvalid());
  ZC_EXPECT(range.getText(manager) == ""_zc);
}

ZC_TEST("SourceLocation ranges extract precisely the bytes before the end location") {
  SourceManager manager;
  const auto id = manager.addMemBufferCopy("hello world"_zcb, "range.zom"_zc);
  const auto start = manager.getLocForOffset(id, 6);
  const auto end = manager.getRangeForBuffer(id).getEnd();
  const SourceRange range(start, end);
  const CharSourceRange chars = CharSourceRange::getCharRange(start, end);
  ZC_EXPECT(range.isValid());
  ZC_EXPECT(range.getLength() == 5);
  ZC_EXPECT(range.getText(manager) == "world"_zc);
  ZC_EXPECT(chars.getIsCharRange());
  ZC_EXPECT(chars.contains(start));
  ZC_EXPECT(!chars.contains(end));
  ZC_EXPECT(chars.getText(manager) == "world"_zc);
}

ZC_TEST("SourceLocation CharSourceRangeInvalid") {
  zomlang::compiler::source::CharSourceRange range;
  zomlang::compiler::source::SourceManager sm;

  zc::StringPtr text = range.getText(sm);
  ZC_EXPECT(text.size() == 0);
}

ZC_TEST("SourceLocation PointerArithmetic") {
  static const char kText[] = "abcdef";
  auto bytes = reinterpret_cast<const zc::byte*>(kText);
  SourceLoc loc(bytes + 3);

  ZC_EXPECT(loc - 2 == bytes + 1);
  ZC_EXPECT(loc + 2 == bytes + 5);
}

}  // namespace source
}  // namespace compiler
}  // namespace zomlang
