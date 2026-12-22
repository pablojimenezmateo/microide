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
      "enum class ActionId {\n  Reachable,\n  Orphan,\n  ContextMenuOnly,\n  NeverHandled,\n";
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
      "void Unhandled(){ MenuItem(ActionId::NeverHandled); }\n"
      "void Handle(ActionId id){\n"
      "  switch (id) {\n"
      "    case ActionId::Reachable:\n"
      "    case ActionId::Orphan:\n"
      "    case ActionId::ContextMenuOnly:\n"
      "      return;\n"
      "  }\n"
      "}\n";
  for (int i = 0; i < 25; ++i) {
    const std::string n = std::to_string(i);
    uses += "void P" + n + "(){ Bind(ActionId::Padding" + n + "); }\n";
    uses += "void H" + n + "(ActionId id){ switch (id) {\n    case ActionId::Padding" + n +
            ":\n      return;\n  } }\n";
  }
  WriteFile(root / "src/workspace/Uses.cpp", uses);

  const RuleResult flagged = CheckEveryActionIdIsReachable(root);
  Expect(flagged.violations.size() == 2,
         "exactly the unproduced action and the unhandled action must be flagged, got " +
             std::to_string(flagged.violations.size()));
  const bool flags_orphan =
      std::any_of(flagged.violations.begin(), flagged.violations.end(), [](const Violation& v) {
        return v.message.find("Orphan") != std::string::npos &&
               v.message.find("nothing produces it") != std::string::npos;
      });
  const bool flags_unhandled =
      std::any_of(flagged.violations.begin(), flagged.violations.end(), [](const Violation& v) {
        return v.message.find("NeverHandled") != std::string::npos &&
               v.message.find("never appears as a `case") != std::string::npos;
      });
  Expect(flags_orphan, "the case-only action must be flagged as unproduced");
  Expect(flags_unhandled, "the produced-but-uncased action must be flagged as unhandled");

  WriteFile(root / "src/workspace/Uses.cpp",
            uses + "void Fix(){ Dispatch(ActionId::Orphan); }\n" +
                "void FixB(ActionId id){ switch (id) {\n    case ActionId::NeverHandled:\n"
                "      return;\n  } }\n");
  Expect(CheckEveryActionIdIsReachable(root).violations.empty(),
         "a producer for one and a case label for the other clears both halves");

  const std::string produced = uses + "void Fix(){ Dispatch(ActionId::Orphan); }\n";
  WriteFile(root / "src/workspace/Uses.cpp",
            produced + "constexpr ActionTable<ActionHandler> kHandlers = [] {\n"
                       "  table.Assign(InProject<Run>, {Id::Padding0,\n                Id::NeverHandled});\n}();\n");
  Expect(CheckEveryActionIdIsReachable(root).violations.empty(), "a row of a handler table handles its actions");
  WriteFile(root / "src/workspace/Uses.cpp",
            produced + "constexpr ActionTable<ActionAvailabilityRule> kRules = [] {\n"
                       "  table.Assign(Always, {Id::NeverHandled});\n}();\n");
  Expect(CheckEveryActionIdIsReachable(root).violations.size() == 1,
         "a row of a table that says when an action may run handles nothing");
}

}
