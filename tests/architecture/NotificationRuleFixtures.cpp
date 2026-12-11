#include "architecture/ArchitectureRuleFixtures.h"

#include "TestSupport.h"
#include "architecture/WorkspaceCoordinatorArchitectureRules.h"

#include <filesystem>
#include <string>

namespace microide::tests::architecture {

void RunOutputRevealRuleFixtures() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path();
  const std::filesystem::path factory =
      root / "src/workspace/actions/WorkspaceActionServicesContextFactory.cpp";
  const std::filesystem::path chrome = root / "src/workspace/WorkspaceTabStripChrome.cpp";
  const std::filesystem::path debug_console = root / "src/workspace/shell/WorkspaceShellLsp.cpp";
  const std::string user_reveal = "void F(P& p){ p.panel.content = PanelContentKind::Output; }\n";
  WriteFile(factory, user_reveal);
  WriteFile(chrome, user_reveal);
  WriteFile(debug_console, user_reveal);

  const std::filesystem::path probe = root / "src/workspace/git/GitOperationService.cpp";
  const auto flags = [&](const std::filesystem::path& path, const std::string& source) {
    WriteFile(path, source);
    const RuleResult result = CheckOnlyUserActionsRevealOutput(root);
    std::filesystem::remove(path);
    return !result.violations.empty();
  };
  const auto passes = [&](const std::filesystem::path& path, const std::string& source) {
    WriteFile(path, source);
    const RuleResult result = CheckOnlyUserActionsRevealOutput(root);
    std::filesystem::remove(path);
    return result.violations.empty() && result.missing_targets.empty();
  };

  Expect(flags(probe, "void G(){ callbacks_.show_output_panel(kOutputChannelId); }\n"),
         "the output-reveal rule must flag a service calling show_output_panel");
  Expect(flags(root / "src/workspace/git/GitOperationService.h",
               "struct Callbacks { std::function<void(std::string_view)> show_output_panel; };\n"),
         "the output-reveal rule must flag a callbacks struct that declares show_output_panel");
  Expect(flags(probe,
               "void G(P& p){ p.panel.content = WorkspaceShell::PanelContentKind::Output; }\n"),
         "the output-reveal rule must flag a service switching the panel to an output channel");
  Expect(passes(probe,
                "void G(R& r){ r.actions.push_back(DetailsAction(kOutputChannelId)); }\n"
                "bool H(P& p){ return p.panel.content == PanelContentKind::Output; }\n"),
         "the output-reveal rule must pass Details on the toast and a read of the panel kind");
  Expect(passes(probe, "// was show_output_panel until 2026-12-11\nint k = 0;\n"),
         "the output-reveal rule must not flag a comment");
  Expect(passes(root / "src/workspace/testaccess/WorkspaceShellTestAccessProbe.inc",
                "void T(P& p){ p.panel.content = WorkspaceShell::PanelContentKind::Output; }\n"),
         "the output-reveal rule must exempt the test access backdoor");
  Expect(passes(factory, user_reveal), "the output-reveal rule must pass a reveal-owner file");

  std::filesystem::remove(debug_console);
  Expect(!CheckOnlyUserActionsRevealOutput(root).missing_targets.empty(),
         "the output-reveal rule must report a moved reveal-owner file instead of going green");
}

}
