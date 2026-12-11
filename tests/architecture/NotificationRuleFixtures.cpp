#include "architecture/ArchitectureRuleFixtures.h"

#include "TestSupport.h"
#include "architecture/WorkspaceCoordinatorArchitectureRules.h"

#include <filesystem>
#include <string>

namespace microide::tests::architecture {

void RunOutputRevealRuleFixtures() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path();
  const std::string reveal = "void WorkspaceShell::ShowOutputChannel(std::string_view id) {\n"
                             "  context_.current_project_state.panel.content = PanelContentKind::Output;\n}\n";
  const std::string user_show = "void F(S& s){ s.ShowOutputChannel(\"lsp.references\"); }\n";
  const std::filesystem::path reveal_site = root / "src/workspace/shell/WorkspaceShellOutput.cpp";
  const std::filesystem::path factory = root / "src/workspace/actions/WorkspaceActionServicesContextFactory.cpp";
  const std::filesystem::path debug_console = root / "src/workspace/shell/WorkspaceShellLsp.cpp";
  WriteFile(reveal_site, reveal);
  for (const char* file :
       {"src/workspace/shell/WorkspaceShellMembers.inc", "src/workspace/shell/WorkspaceShellBootstrapper.cpp",
        "src/workspace/actions/WorkspaceActionServicesContextFactory.cpp", "src/workspace/actions/WorkspaceActionServices.h",
        "src/workspace/actions/WorkspaceActionServices.cpp", "src/workspace/actions/WorkspaceGlobalActionExecutor.cpp",
        "src/workspace/WorkspaceTabStripChrome.h",
        "src/workspace/WorkspaceTabStripChrome.cpp", "src/workspace/shell/WorkspaceShellLsp.cpp",
        "src/workspace/assist/NavigationAssist.h", "src/workspace/assist/NavigationAssist.cpp"}) {
    WriteFile(root / file, user_show);
  }

  const std::filesystem::path probe = root / "src/workspace/git/GitOperationService.cpp";
  const auto check_with = [&](const std::filesystem::path& path, const std::string& source) {
    const bool existed = std::filesystem::exists(path);
    const std::string previous = existed ? ReadFile(path) : std::string{};
    WriteFile(path, source);
    RuleResult result = CheckOnlyUserActionsRevealOutput(root);
    if (existed) {
      WriteFile(path, previous);
    } else {
      std::filesystem::remove(path);
    }
    return result;
  };
  const auto flags = [&](const std::filesystem::path& path, const std::string& source) {
    return !check_with(path, source).violations.empty();
  };
  const auto passes = [&](const std::filesystem::path& path, const std::string& source) {
    const RuleResult result = check_with(path, source);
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
  Expect(flags(probe, "void G(O& o){ o.show_output_channel(kOutputChannelId); }\n"),
         "the output-reveal rule must flag a service showing an output channel through the shell");
  Expect(flags(factory, "void F(P& p){ p.panel.content = PanelContentKind::Output; }\n"),
         "the output-reveal rule must flag a switch outside ShowOutputChannel, even in a user-action file");
  Expect(passes(probe,
                "void G(R& r){ r.actions.push_back(DetailsAction(kOutputChannelId)); }\n"
                "bool H(P& p){ return p.panel.content == PanelContentKind::Output; }\n"),
         "the output-reveal rule must pass Details on the toast and a read of the panel kind");
  Expect(passes(probe, "// was show_output_panel until 2026-12-11\nint k = 0;\n"),
         "the output-reveal rule must not flag a comment");
  Expect(passes(root / "src/workspace/testaccess/WorkspaceShellTestAccessProbe.inc",
                "void T(P& p){ p.panel.content = WorkspaceShell::PanelContentKind::Output; }\n"),
         "the output-reveal rule must exempt the test access backdoor");
  Expect(passes(factory, user_show), "the output-reveal rule must pass a user action showing a channel");
  Expect(passes(reveal_site, reveal), "the output-reveal rule must pass the one switch in ShowOutputChannel");

  std::filesystem::remove(debug_console);
  Expect(!CheckOnlyUserActionsRevealOutput(root).missing_targets.empty(),
         "the output-reveal rule must report a moved reveal-owner file instead of going green");
}

}
