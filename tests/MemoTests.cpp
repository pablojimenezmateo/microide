#include "TestRunner.h"
#include "TestSupport.h"
#include "util/Memo.h"

#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace microide::tests {
namespace {

using NamedCount = util::Memo<std::tuple<std::string, int>, std::string>;

void TestFillsOnlyWhenTheKeyChanges() {
  NamedCount memo;
  int fills = 0;
  const auto get = [&](std::string_view name, int count) {
    return memo.Get(std::tie(name, count), [&](std::string& text) {
      ++fills;
      text.assign(name).append(std::to_string(count));
    });
  };
  Expect(get("a", 1) == "a1" && get("a", 1) == "a1" && fills == 1, "the same key is filled once");
  Expect(get("a", 2) == "a2" && fills == 2, "a changed key is filled again");
  memo.Reset();
  Expect(get("a", 2) == "a2" && fills == 3, "a reset memo fills again for the same key");
}

void TestAFillThatThrowsIsNotRemembered() {
  NamedCount memo;
  const std::tuple<std::string, int> key{"a", 1};
  bool threw = false;
  try {
    (void)memo.Get(key, [](std::string&) { throw std::runtime_error("no"); });
  } catch (const std::runtime_error&) {
    threw = true;
  }
  Expect(threw, "the error reaches the caller");
  Expect(memo.Get(key, [](std::string& text) { text = "made"; }) == "made", "the next read fills it");
}

}

void RegisterMemoTests(std::vector<TestCase>& tests) {
  AddTest(tests, "Memo/FillsOnlyWhenTheKeyChanges", TestFillsOnlyWhenTheKeyChanges);
  AddTest(tests, "Memo/AFillThatThrowsIsNotRemembered", TestAFillThatThrowsIsNotRemembered);
}

}
