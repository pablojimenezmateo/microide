#include "TestRunner.h"
#include "TestSupport.h"
#include "workspace/actions/ActionHandler.h"

#include <algorithm>
#include <cstddef>
#include <span>
#include <string>
#include <vector>

namespace microide::tests {
namespace {

using namespace microide::workspace;

void TestEveryActionHasExactlyOneHandler() {
  const std::span<const ActionHandlerLookup> families = ActionHandlerFamilies();
  std::string wrong;
  for (std::size_t index = 0; index < kActionIdCount; ++index) {
    const auto id = static_cast<ActionId>(index);
    const auto handlers =
        std::ranges::count_if(families, [id](ActionHandlerLookup find) { return find(id) != nullptr; });
    if (handlers != 1) {
      wrong += " #" + std::to_string(index) + " has " + std::to_string(handlers) + ";";
    }
  }
  Expect(wrong.empty(), "each ActionId, by its place in the enum, has exactly one handler:" + wrong);
}

}

void RegisterActionHandlerTests(std::vector<TestCase>& tests) {
  AddTest(tests, "ActionHandler/EveryActionHasExactlyOneHandler", TestEveryActionHasExactlyOneHandler);
}

}
