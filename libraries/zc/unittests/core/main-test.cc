#include "zc/core/main.h"

#include "zc/core/vector.h"
#include "zc/ztest/test.h"

namespace zc {
namespace {

ZC_TEST("MainBuilder passes short and long option values to the same callback") {
  TopLevelProcessContext context("main-test");
  Vector<StringPtr> outputNames;
  auto run = MainBuilder(context, "test", "Parse output options.")
                 .addOptionWithArg(
                     {'o', "output"},
                     [&](StringPtr name) {
                       outputNames.add(name);
                       return true;
                     },
                     "FILE", "Set the output file.")
                 .build();

  const StringPtr arguments[] = {"-ofirst", "--output=second"};
  run(context.getProgramName(), arrayPtr(arguments));

  ZC_ASSERT(outputNames.size() == 2);
  ZC_EXPECT(outputNames[0] == "first");
  ZC_EXPECT(outputNames[1] == "second");
}

}  // namespace
}  // namespace zc
