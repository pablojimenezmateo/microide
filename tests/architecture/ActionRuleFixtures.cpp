#include "architecture/ArchitectureRuleFixtures.h"

#include "TestSupport.h"
#include "architecture/WorkspaceShellArchitectureRules.h"

#include <algorithm>
#include <filesystem>
#include <string>
#include <string_view>

namespace microide::tests::architecture {

void RunActionIdReachabilityRuleFixtures() {
  TemporaryDirectory action_dir;
  const std::filesystem::path& root = action_dir.path();
  std::filesystem::create_directories(root / "src/workspace");

  const char* kEnum =
      "enum class ActionId {\n"
      "  Reachable,\n"
      "  Orphan,\n"
      "  ContextMenuOnly,\n"
      "  Commented,  // Orphan is named here in a comment only\n"
      "};\n";
  WriteFile(root / "src/workspace/actions/WorkspaceActionTypes.h", kEnum);
  Expect(!CheckEveryActionIdIsReachable(root).violations.empty(),
         "a too-small ActionId parse must fail loudly, not pass vacuously");

  std::string enum_text =
      "enum class ActionId {\n  Reachable,\n  Orphan,\n  ContextMenuOnly,\n  Offered,\n";
  for (int i = 0; i < 25; ++i) {
    enum_text += "  Padding" + std::to_string(i) + ",\n";
  }
  enum_text += "};\n";
  const auto counted_from = [](std::string_view id) {
    return "inline constexpr std::size_t kActionIdCount = static_cast<std::size_t>(ActionId::" + std::string(id) +
           ") + 1;\n";
  };
  WriteFile(root / "src/workspace/actions/WorkspaceActionTypes.h", enum_text + counted_from("Padding23"));
  const auto counts_short = [&] {
    const RuleResult counted = CheckEveryActionIdIsReachable(root);
    return std::ranges::any_of(counted.violations, [](const Violation& violation) {
      return violation.message.find("kActionIdCount") != std::string::npos;
    });
  };
  Expect(counts_short(), "an ActionId added past the counted one must fail");
  WriteFile(root / "src/workspace/actions/WorkspaceActionTypes.h", enum_text + counted_from("Padding24"));
  Expect(!counts_short(), "a count from the last ActionId passes");

  std::string uses =
      "void Menu(){ MenuItem(ActionId::Reachable); }\n"
      "void Ctx(){ Dispatch(ActionId::ContextMenuOnly); }\n"
      "void Offer(){ MenuItem(ActionId::Offered); }\n"
      "void Handle(ActionId id){\n"
      "  switch (id) {\n"
      "    case ActionId::Reachable:\n"
      "    case ActionId::Orphan:\n"
      "      return;\n"
      "  }\n"
      "}\n"
      "constexpr auto kHandlers = [] { table.Assign(Run, {Id::Orphan}); }();\n";
  for (int i = 0; i < 25; ++i) {
    uses += "void P(){ Bind(ActionId::Padding" + std::to_string(i) + "); }\n";
  }
  WriteFile(root / "src/workspace/Uses.cpp", uses);
  const RuleResult flagged = CheckEveryActionIdIsReachable(root);
  Expect(flagged.violations.size() == 1 && flagged.violations[0].message.find("Orphan") != std::string::npos &&
             flagged.violations[0].message.find("nothing produces it") != std::string::npos,
         "exactly the action that only a case label and a handler table name must be flagged, got " +
             std::to_string(flagged.violations.size()));

  WriteFile(root / "src/workspace/Uses.cpp", uses + "void Fix(){ Dispatch(ActionId::Orphan); }\n");
  Expect(CheckEveryActionIdIsReachable(root).violations.empty(), "a producer clears it");
}

}
