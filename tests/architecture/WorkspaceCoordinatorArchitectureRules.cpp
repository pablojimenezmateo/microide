#include "architecture/WorkspaceCoordinatorArchitectureRules.h"

#include "TestSupport.h"
#include "architecture/ArchitectureFileScanner.h"
#include "architecture/SourcePattern.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <map>
#include <optional>
#include <utility>
#include <vector>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <string_view>

namespace microide::tests::architecture {

RuleResult CheckNoSynchronousSubprocessWaitInWorkspace(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "synchronous subprocess wait in workspace";
  result.hard_fail = true;
  const SourcePattern pattern(
      R"(\bSubprocess::Wait\s*\(|\bwaitpid\s*\(|\bWaitForSingleObject\s*\(|\bWaitForMultipleObjects\s*\()");
  for (const auto& entry :
       std::filesystem::recursive_directory_iterator(repo_root / "src/workspace")) {
    if (!entry.is_regular_file() ||
        (entry.path().extension() != ".h" && entry.path().extension() != ".cpp")) {
      continue;
    }
    const std::string text = ReadText(entry.path());
    AppendViolations(result, entry.path(), text, pattern,
                     "workspace code must not block on subprocess wait; use ProjectBackgroundExecutor");
  }
  return result;
}

RuleResult CheckLspDidOpenIsNonBlocking(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "LSP didOpen/didChange synchronous send from ActivateTab";
  result.hard_fail = true;
  const std::filesystem::path target_path = repo_root / "src/workspace/coordinators/WorkspaceTabCoordinator.cpp";
  if (!RequireRuleTarget(result, target_path)) {
    return result;
  }
  const std::string text = ReadText(target_path);

  const std::string activate_signature = "void TabCoordinator::Activate(std::size_t index)";
  const std::size_t activate_pos = text.find(activate_signature);
  if (activate_pos == std::string::npos) {
    return result;
  }
  const std::size_t body_start = text.find('{', activate_pos);
  if (body_start == std::string::npos) {
    return result;
  }

  std::size_t body_end = body_start;
  int depth = 0;
  for (; body_end < text.size(); ++body_end) {
    if (text[body_end] == '{') {
      ++depth;
    } else if (text[body_end] == '}') {
      --depth;
      if (depth == 0) {
        break;
      }
    }
  }
  if (body_end <= body_start || body_end >= text.size()) {
    return result;
  }

  const std::string activate_body = text.substr(body_start + 1, body_end - body_start - 1);
  const SourcePattern sync_lsp_dispatch_pattern(
      R"(\b(DidOpen|DidChange|DidChangeIncremental|EnsureLspDocumentOpen|NotifyLspBufferOpen|notify_lsp_buffer_open)\s*\()");
  SourceMatch match;
  if (Search(activate_body, match, sync_lsp_dispatch_pattern)) {
    result.violations.push_back(
        Violation{target_path, 1,
                  "TabCoordinator::Activate must not synchronously dispatch LSP didOpen/didChange"});
  }
  return result;
}

RuleResult CheckTextViewportNoCombinedLayoutRevision(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "TextViewport tiered revisions (no combined layout_revision)";
  result.hard_fail = true;
  const std::filesystem::path header = repo_root / "src/editor/TextViewport.h";
  if (!RequireRuleTarget(result, header)) {
    return result;
  }
  const std::string text = ReadText(header);
  const SourcePattern pattern(R"(\blayout_revision\b)");
  AppendCodeMaskRegexViolations(
      result, header, text, pattern,
      "do not reintroduce a combined layout_revision on TextViewport::DocumentState; "
      "use content_revision / syntax_revision / layout_shape_revision / "
      "presentation_revision per openspec change split-layout-revision-tiers");
  return result;
}

RuleResult CheckNoLegacyPersistenceSymbols(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "legacy persistence symbols";
  result.hard_fail = true;
  const std::array<std::string_view, 8> forbidden = {
      "WorkspacePersistenceLegacyFormat", "EncodeSessionNodePath", "DecodeSessionNodePath",
      "ParseUserConfigText",             "ParseProjectConfigText", "ParseProjectSessionText",
      "ParseWorkspaceSessionText",       "WorkspacePersistenceLegacyImporter",
  };

  for (const auto& root_dir : {repo_root / "src", repo_root / "tests", repo_root / "tools"}) {
    if (!RequireRuleTarget(result, root_dir)) {
      continue;
    }
    for (const auto& entry : std::filesystem::recursive_directory_iterator(root_dir)) {
      if (!entry.is_regular_file()) {
        continue;
      }
      const std::string ext = entry.path().extension().string();
      if (ext != ".h" && ext != ".hpp" && ext != ".cpp" && ext != ".cc" && ext != ".cxx" &&
          ext != ".inc") {
        continue;
      }
      const std::string text = ReadText(entry.path());
      for (const std::string_view symbol : forbidden) {
        for (const std::size_t pos : FindCodeLiteralOccurrences(text, symbol)) {
          result.violations.push_back(Violation{
              .path = entry.path(),
              .line = LineNumberAt(text, pos),
              .message = "remove legacy persistence symbol: " + std::string(symbol),
          });
        }
      }
    }
  }
  return result;
}

RuleResult CheckReactivationDoesNotReloadPlugins(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "project reactivation must refresh, not reload, plugins";
  result.hard_fail = true;
  const std::filesystem::path path = repo_root / "src/workspace/services/ProjectCatalogService.cpp";
  if (!std::filesystem::exists(path)) {
    result.violations.push_back(Violation{
        .path = path,
        .line = 1,
        .message = "reactivation rule target moved — re-anchor to the TU hosting the "
                   "project reactivation flow",
    });
    return result;
  }
  const std::string text = ReadRuleTarget(result, path);
  AppendCodeMaskRegexViolations(
      result, path, text,
      SourcePattern(R"(\b(?:ReloadPluginsForCurrentProject|reload_plugins_for_current_project)\b)"),
      "project reactivation must not reload plugins; use the "
      "refresh_plugin_surfaces_for_reactivation seam");
  if (text.find("refresh_plugin_surfaces_for_reactivation") == std::string::npos) {
    result.violations.push_back(Violation{
        .path = path,
        .line = 1,
        .message = "reactivation refresh seam not found — if the flow moved, re-anchor this "
                   "rule to the new TU",
    });
  }
  return result;
}

RuleResult CheckNoFallbackEditorViewportSymbols(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "no fallback editor viewport symbols";
  result.hard_fail = true;
  for (const auto& root_dir : {repo_root / "src", repo_root / "tests", repo_root / "tools"}) {
    if (!RequireRuleTarget(result, root_dir)) {
      continue;
    }
    for (const auto& entry : std::filesystem::recursive_directory_iterator(root_dir)) {
      if (!entry.is_regular_file()) {
        continue;
      }
      const std::string ext = entry.path().extension().string();
      if (ext != ".h" && ext != ".hpp" && ext != ".cpp" && ext != ".cc" && ext != ".cxx" &&
          ext != ".inc") {
        continue;
      }
      const std::string text = ReadText(entry.path());
      for (const std::size_t pos : FindCodeLiteralOccurrences(text, "text_viewport_")) {
        result.violations.push_back(Violation{
            .path = entry.path(),
            .line = LineNumberAt(text, pos),
            .message = "the fallback editor viewport member was deleted intentionally; resolve "
                       "the active viewport through EditorTabService::ActiveViewport()",
        });
      }
    }
  }
  return result;
}

RuleResult CheckNoExecutorPostThenFutureGetInWorkspace(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "workspace executor-post-then-future-get anti-pattern";
  result.hard_fail = true;
  const SourcePattern pattern(R"(\bget_future\s*\()");
  for (const auto& entry :
       std::filesystem::recursive_directory_iterator(repo_root / "src/workspace")) {
    if (!entry.is_regular_file() || entry.path().extension() != ".cpp") {
      continue;
    }
    const std::string text = ReadText(entry.path());
    AppendCodeMaskRegexViolations(
        result, entry.path(), text, pattern,
        "do not hand work to another thread and wait on its future from the caller — "
        "either run inline or restructure to async completion");
  }
  return result;
}

RuleResult CheckNoSynchronousSubprocessInWorkspace(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "synchronous subprocess call in workspace";
  result.hard_fail = true;
  const SourcePattern pattern(
      R"(\b(platform|project)::RunSubprocess\s*\(|[Ll]auncher(\(\))?\s*(\.|->)\s*Run\s*\()");
  const std::array<std::string_view, 1> allowed_files = {
      "SaveFormatterService.cpp",
  };
  bool saw_allowlisted_match = false;
  for (const auto& entry :
       std::filesystem::recursive_directory_iterator(repo_root / "src/workspace")) {
    if (!entry.is_regular_file() || entry.path().extension() != ".cpp") {
      continue;
    }
    if (std::find(allowed_files.begin(), allowed_files.end(),
                  entry.path().filename().string()) != allowed_files.end()) {
      if (Search(ReadText(entry.path()), pattern)) {
        saw_allowlisted_match = true;
      }
      continue;
    }
    const std::string text = ReadText(entry.path());
    AppendCodeMaskRegexViolations(
        result, entry.path(), text, pattern,
        "workspace code must not run synchronous subprocesses; post the work to a "
        "worker (SaveFormatterService, ProjectBackgroundExecutor)");
  }
  if (!saw_allowlisted_match) {
    result.missing_targets.push_back(Violation{
        .path = repo_root / "src/workspace/services/SaveFormatterService.cpp",
        .line = 1,
        .message = "the one allowlisted subprocess spawn is gone from this file; either it "
                   "moved (repoint the allowlist) or the formatter stopped being a "
                   "subprocess — either way this rule is no longer scanning for the call "
                   "form it exists to bound",
    });
  }

  const SourcePattern run_blocking(R"(\bRunBlocking\s*\()");
  bool saw_run_blocking = false;
  for (const auto& entry :
       std::filesystem::recursive_directory_iterator(repo_root / "src/workspace")) {
    if (!entry.is_regular_file() || entry.path().extension() != ".cpp") {
      continue;
    }
    const std::string filename = entry.path().filename().string();
    const std::string text = ReadText(entry.path());
    if (filename == "SaveFormatterService.cpp" ||
        filename == "WorkspaceTabCoordinatorShellBridge.cpp") {
      if (Search(text, run_blocking)) {
        saw_run_blocking = true;
      }
      continue;
    }
    AppendCodeMaskRegexViolations(
        result, entry.path(), text, run_blocking,
        "only the save pipeline may wait on a formatter from the shell thread; an "
        "interactive save defers (SaveMode::Deferred) and its completion finishes it");
  }
  if (!saw_run_blocking) {
    result.missing_targets.push_back(Violation{
        .path = repo_root / "src/workspace/coordinators/WorkspaceTabCoordinatorShellBridge.cpp",
        .line = 1,
        .message = "no RunBlocking call remains in the save pipeline; if the blocking save "
                   "path is genuinely gone this half of the rule should be deleted, not "
                   "left scanning for nothing",
    });
  }
  return result;
}


RuleResult CheckOverlayDismissalIsCentralized(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "overlay dismissal must not bare-assign overlay.visible = false";
  result.hard_fail = true;
  const SourcePattern pattern(R"(overlay\.visible\s*=\s*false)");
  const std::array<std::string_view, 2> allowed_files = {
      "WorkspaceShellOverlay.cpp",
      "WorkspacePersistenceCoordinatorSessionRestore.cpp",
  };
  for (const auto& entry :
       std::filesystem::recursive_directory_iterator(repo_root / "src/workspace")) {
    if (!entry.is_regular_file() || entry.path().extension() != ".cpp") {
      continue;
    }
    const std::string filename = entry.path().filename().string();
    if (std::find(allowed_files.begin(), allowed_files.end(), filename) != allowed_files.end()) {
      continue;
    }
    const std::string text = ReadText(entry.path());
    AppendCodeMaskRegexViolations(
        result, entry.path(), text, pattern,
        "hide overlays via WorkspaceShell::DismissOverlay or HideOverlay(state), not a bare "
        "overlay.visible = false (which strands keyboard focus)");
  }
  return result;
}

RuleResult CheckOnlyUserActionsRevealOutput(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "only a user action opens an output channel; a service's toast offers Details";
  result.hard_fail = true;
  const SourcePattern reveal_callback(R"(\bshow_output_panel\b)");
  const SourcePattern output_reveal(R"(\bcontent\s*=\s*(?:\w+::)*PanelContentKind::Output\b)");
  const SourcePattern show_channel(R"(\b(?:ShowOutputChannel|show_output_channel|show_listing)\b)");
  constexpr std::string_view kRevealSite = "src/workspace/shell/WorkspaceShellOutput.cpp";
  const std::array<std::string_view, 12> show_callers = {
      kRevealSite,
      "src/workspace/shell/WorkspaceShellMembers.inc",
      "src/workspace/shell/WorkspaceShellBootstrapper.cpp",
      "src/workspace/actions/WorkspaceActionServicesContextFactory.cpp",
      "src/workspace/actions/WorkspaceActionServices.h",
      "src/workspace/actions/WorkspaceActionServices.cpp",
      "src/workspace/actions/WorkspaceGlobalActionExecutor.cpp",
      "src/workspace/WorkspaceTabStripChrome.h",
      "src/workspace/WorkspaceTabStripChrome.cpp",
      "src/workspace/shell/WorkspaceShellLsp.cpp",
      "src/workspace/assist/NavigationAssist.h",
      "src/workspace/assist/NavigationAssist.cpp",
  };
  for (const std::string_view file : show_callers) {
    (void)RequireRuleTarget(result, repo_root / file);
  }
  const std::filesystem::path workspace = repo_root / "src/workspace";
  if (!RequireRuleTarget(result, workspace)) {
    return result;
  }
  for (const auto& entry : std::filesystem::recursive_directory_iterator(workspace)) {
    if (!entry.is_regular_file()) {
      continue;
    }
    const std::filesystem::path extension = entry.path().extension();
    if (extension != ".cpp" && extension != ".h" && extension != ".inc") {
      continue;
    }
    const std::filesystem::path relative = entry.path().lexically_relative(repo_root);
    if (relative.parent_path().filename() == "testaccess") {
      continue;
    }
    const std::string text = ReadText(entry.path());
    AppendCodeMaskRegexViolations(
        result, entry.path(), text, reveal_callback,
        "a service never opens the output panel: post the notification with "
        "DetailsAction(channel id) and let the user open it");
    const std::string relative_text = relative.generic_string();
    if (relative_text != kRevealSite) {
      AppendCodeMaskRegexViolations(
          result, entry.path(), text, output_reveal,
          "the panel switches to an output channel only in WorkspaceShell::ShowOutputChannel");
    }
    if (std::find(show_callers.begin(), show_callers.end(), relative_text) == show_callers.end()) {
      AppendCodeMaskRegexViolations(
          result, entry.path(), text, show_channel,
          "only a user action (a command, a panel tab, the debug console, the listing a user asked for) "
          "shows an output channel; a service posts DetailsAction(channel id) on its notification instead");
    }
  }
  return result;
}

RuleResult CheckEditorGroupsMutateWithTheSplitTree(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "editor group mutations must carry the split tree with them";
  result.hard_fail = true;
  const SourcePattern mutation_pattern(
      R"(editor_groups\s*\.\s*(?:insert|erase|clear|push_back|emplace_back|emplace|resize|pop_back|assign)\s*\()");
  const SourcePattern tree_pattern(
      R"(editor_split\s*\.\s*(?:InsertLeaf|RemoveLeaf|Reset|ResetToEvenSplit|Load)\s*\()");
  std::size_t scanned_mutations = 0;
  for (const auto& entry :
       std::filesystem::recursive_directory_iterator(repo_root / "src/workspace")) {
    if (!entry.is_regular_file()) {
      continue;
    }
    const std::filesystem::path extension = entry.path().extension();
    if (extension != ".cpp" && extension != ".inc") {
      continue;
    }
    const std::string text = ReadText(entry.path());
    const std::vector<bool> is_code = BuildCodeMask(text);
    const auto in_code = [&is_code](std::size_t begin, std::size_t end) {
      for (std::size_t i = begin; i < end && i < is_code.size(); ++i) {
        if (!is_code[i]) {
          return false;
        }
      }
      return true;
    };
    bool names_tree = false;
    for (SourceMatchIterator it(text.begin(), text.end(), tree_pattern), last; it != last; ++it) {
      const std::size_t begin = static_cast<std::size_t>(it->position());
      if (in_code(begin, begin + static_cast<std::size_t>(it->length()))) {
        names_tree = true;
        break;
      }
    }
    for (SourceMatchIterator it(text.begin(), text.end(), mutation_pattern), last; it != last;
         ++it) {
      const std::size_t begin = static_cast<std::size_t>(it->position());
      if (!in_code(begin, begin + static_cast<std::size_t>(it->length()))) {
        continue;
      }
      ++scanned_mutations;
      if (names_tree) {
        continue;
      }
      result.violations.push_back(Violation{
          .path = entry.path(),
          .line = LineNumberAt(text, begin),
          .message = "this changes `editor_groups` in a TU that never calls a structural "
                     "`editor_split` method (InsertLeaf/RemoveLeaf/Reset/ResetToEvenSplit/Load) "
                     "— the split tree's leaves ARE the groups, so a group added or dropped here "
                     "leaves the tree disagreeing about how many panes exist, and the extra group "
                     "is silently never drawn. The check is per-TU: pairing each individual "
                     "mutation with its tree call stays a reviewer's job",
      });
    }
  }
  if (scanned_mutations == 0) {
    result.violations.push_back(Violation{
        .path = repo_root / "src/workspace",
        .line = 1,
        .message = "found no editor_groups mutation sites to check; this lint's scan broke and it "
                   "has gone vacuous",
    });
  }
  return result;
}

RuleResult CheckNoDirectGitRepositoryInWorkspace(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "direct GitRepository construction in workspace";
  result.hard_fail = true;
  const SourcePattern pattern(
      R"(\b(?:project::)?GitRepository\b\s*(?:[A-Za-z_]\w*\s*[({]|\())");
  const std::array<std::string_view, 1> allowed_files = {
      "GitRepositoryService.cpp",
  };
  for (const auto& entry :
       std::filesystem::recursive_directory_iterator(repo_root / "src/workspace")) {
    if (!entry.is_regular_file() || entry.path().extension() != ".cpp") {
      continue;
    }
    const std::string filename = entry.path().filename().string();
    if (std::find(allowed_files.begin(), allowed_files.end(), filename) != allowed_files.end()) {
      continue;
    }
    const std::string text = ReadText(entry.path());
    AppendCodeMaskRegexViolations(
        result, entry.path(), text, pattern,
        "workspace code must use GitRepositoryService instead of constructing GitRepository");
  }
  return result;
}

RuleResult CheckTextViewportSpecialMembersAreDefaulted(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "TextViewport copy/move are defaulted";
  result.hard_fail = true;
  const std::filesystem::path header = repo_root / "src/editor/TextViewport.h";
  const std::filesystem::path source = repo_root / "src/editor/TextViewport.cpp";
  const std::string header_text = ReadRuleTarget(result, header);
  const std::string source_text = ReadRuleTarget(result, source);
  if (header_text.empty() || source_text.empty()) {
    return result;
  }
  const std::array<std::string_view, 4> declarations = {
      "TextViewport(const TextViewport& other) = default;",
      "TextViewport& operator=(const TextViewport& other) = default;",
      "TextViewport(TextViewport&& other) noexcept = default;",
      "TextViewport& operator=(TextViewport&& other) noexcept = default;",
  };
  for (const std::string_view declaration : declarations) {
    if (header_text.find(declaration) == std::string::npos) {
      result.violations.push_back(Violation{
          .path = header,
          .line = 1,
          .message = "TextViewport.h no longer declares `" + std::string(declaration) +
                     "`; a hand-written special member must list every member and silently "
                     "drops any it misses -- give the member a transfer-policy type in "
                     "TextViewportMemberPolicies.h instead",
      });
    }
  }
  const SourcePattern definition(
      R"(TextViewport(?:&\s+TextViewport::operator=|::TextViewport)\(\s*(?:const\s+)?TextViewport\s*&&?)");
  AppendCodeMaskRegexViolations(
      result, source, source_text, definition,
      "TextViewport's copy/move are defaulted; an out-of-line definition brings back the "
      "member lists this rule exists to keep out");
  return result;
}

RuleResult CheckSerializeLinesDoesNotMaterializeSnapshot(
    const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "whole-document serialization streams instead of Snapshot()";
  result.hard_fail = true;
  const std::filesystem::path src_dir = repo_root / "src";
  if (!std::filesystem::exists(src_dir)) {
    result.violations.push_back(Violation{
        .path = src_dir, .line = 1,
        .message = "src/ not found; this lint has gone vacuous — repoint it"});
    return result;
  }

  const SourcePattern pattern(R"(SerializeLines\([^;]{0,160}?Snapshot\(\))");
  std::size_t scanned = 0;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(src_dir)) {
    if (!entry.is_regular_file()) {
      continue;
    }
    const std::string ext = entry.path().extension().string();
    if (ext != ".cpp" && ext != ".h" && ext != ".inc") {
      continue;
    }
    if (entry.path().filename() == "StringUtil.h") {
      continue;
    }
    ++scanned;
    const std::string text = ReadText(entry.path());
    if (text.find("Snapshot()") == std::string::npos) {
      continue;
    }
    AppendCodeMaskRegexViolations(
        result, entry.path(), text, pattern,
        "build whole-document text with util::SerializeLinesStreaming("
        "editor::LineSpan(buffer), ending) — SerializeLines(buffer.Snapshot(), ...) "
        "materializes a vector<std::string> with one allocation per line first");
  }
  if (scanned < 100) {
    result.violations.push_back(Violation{
        .path = src_dir, .line = 1,
        .message = "scanned only " + std::to_string(scanned) +
                   " source files; this lint's traversal broke and it has gone vacuous"});
  }
  return result;
}

RuleResult CheckCoordinatorOperationsAreCalled(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "every coordinator Operations field has a caller";
  result.hard_fail = true;

  const std::filesystem::path src_dir = repo_root / "src";

  std::map<std::string, std::filesystem::path> by_include;
  std::map<std::string, std::string> text_of;
  std::map<std::string, std::vector<bool>> code_of;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(src_dir)) {
    if (!entry.is_regular_file()) {
      continue;
    }
    const std::string ext = entry.path().extension().string();
    if (ext != ".cpp" && ext != ".h" && ext != ".inc") {
      continue;
    }
    const std::string key = std::filesystem::relative(entry.path(), src_dir).generic_string();
    by_include[key] = entry.path();
    text_of[key] = ReadText(entry.path());
    code_of[key] = BuildCodeMask(text_of[key]);
  }
  if (text_of.size() < 100) {
    result.violations.push_back(Violation{
        .path = src_dir,
        .line = 1,
        .message = "scanned only " + std::to_string(text_of.size()) +
                   " source files; this lint's traversal broke and it has gone vacuous",
    });
    return result;
  }

  std::map<std::string, std::set<std::string>> includes;
  const SourcePattern include_pattern(R"RX(#\s*include\s+"([^"]+)")RX");
  for (const auto& [key, text] : text_of) {
    for (SourceMatchIterator it(text.begin(), text.end(), include_pattern), last; it != last;
         ++it) {
      const std::string target = it->str(1);
      if (by_include.count(target) != 0) {
        includes[key].insert(target);
      }
    }
  }
  const auto includers_of = [&](const std::string& header) {
    std::set<std::string> seen{header};
    bool grew = true;
    while (grew) {
      grew = false;
      for (const auto& [key, deps] : includes) {
        if (seen.count(key) != 0) {
          continue;
        }
        for (const std::string& dep : deps) {
          if (seen.count(dep) != 0) {
            seen.insert(key);
            grew = true;
            break;
          }
        }
      }
    }
    return seen;
  };

  const auto member_reads = [](const std::string& text, const std::vector<bool>& is_code) {
    std::set<std::string> names;
    const auto is_ident_start = [](unsigned char c) {
      return std::isalpha(c) != 0 || c == '_';
    };
    const auto is_ident = [](unsigned char c) { return std::isalnum(c) != 0 || c == '_'; };
    for (std::size_t i = 0; i < text.size(); ++i) {
      std::size_t after_op = 0;
      if (text[i] == '.') {
        after_op = i + 1;
      } else if (text[i] == '-' && i + 1 < text.size() && text[i + 1] == '>') {
        after_op = i + 2;
      } else {
        continue;
      }
      if (i < is_code.size() && !is_code[i]) {
        continue;
      }
      std::size_t start = after_op;
      while (start < text.size() && std::isspace(static_cast<unsigned char>(text[start])) != 0) {
        ++start;
      }
      if (start >= text.size() || !is_ident_start(static_cast<unsigned char>(text[start]))) {
        continue;
      }
      std::size_t end = start;
      while (end < text.size() && is_ident(static_cast<unsigned char>(text[end]))) {
        ++end;
      }
      std::size_t after = end;
      while (after < text.size() && std::isspace(static_cast<unsigned char>(text[after])) != 0) {
        ++after;
      }
      if (after < text.size() && text[after] == '=' &&
          (after + 1 >= text.size() || text[after + 1] != '=')) {
        continue;
      }
      names.insert(text.substr(start, end - start));
      i = end - 1;
    }
    return names;
  };
  std::map<std::string, std::set<std::string>> reads_of;
  for (const auto& [key, text] : text_of) {
    reads_of.emplace(key, member_reads(text, code_of.at(key)));
  }

  const SourcePattern field_pattern(R"(std::function\s*<.*>\s+([a-z_][a-z0-9_]*)\s*;)");
  std::size_t structs_seen = 0;
  std::size_t fields_seen = 0;
  for (const auto& [key, text] : text_of) {
    if (key.rfind("workspace/", 0) != 0 || !key.ends_with(".h") ||
        text.find("struct Operations") == std::string::npos) {
      continue;
    }
    const std::vector<bool>& is_code = code_of.at(key);

    std::vector<std::pair<std::string, std::size_t>> fields;
    {
      std::size_t offset = 0;
      std::size_t line = 1;
      bool inside = false;
      int depth = 0;
      std::size_t cursor = 0;
      while (cursor <= text.size()) {
        const std::size_t newline = text.find('\n', cursor);
        const std::string raw = text.substr(
            cursor, newline == std::string::npos ? std::string::npos : newline - cursor);
        const bool code_line = offset < is_code.size() && is_code[offset];
        if (!inside && code_line && raw.find("struct Operations") != std::string::npos) {
          inside = true;
          depth = 0;
          ++structs_seen;
        }
        if (inside) {
          for (const char ch : raw) {
            if (ch == '{') {
              ++depth;
            } else if (ch == '}') {
              --depth;
            }
          }
          SourceMatch match;
          if (code_line && Search(raw, match, field_pattern)) {
            fields.emplace_back(match.str(1), line);
            ++fields_seen;
          }
          if (depth <= 0 && raw.find('}') != std::string::npos) {
            inside = false;
          }
        }
        offset += raw.size() + 1;
        ++line;
        cursor = newline == std::string::npos ? text.size() + 1 : newline + 1;
      }
    }
    if (fields.empty()) {
      continue;
    }

    const std::set<std::string> scope = includers_of(key);
    for (const auto& [name, line] : fields) {
      bool called = false;
      for (const std::string& reader : scope) {
        if (reads_of.at(reader).count(name) != 0) {
          called = true;
          break;
        }
      }
      if (called) {
        continue;
      }
      result.violations.push_back(Violation{
          .path = by_include.at(key),
          .line = line,
          .message = "Operations field `" + name +
                     "` is wired up but never called by anything that includes this header. "
                     "Either call it, or delete the field and its initializer — a hook nobody "
                     "invokes reads as part of the contract while doing nothing",
      });
    }
  }
  if (structs_seen < 20 || fields_seen < 200) {
    result.violations.push_back(Violation{
        .path = repo_root / "src/workspace",
        .line = 1,
        .message = "found only " + std::to_string(structs_seen) + " Operations structs and " +
                   std::to_string(fields_seen) +
                   " std::function fields; the declaration shape changed and this lint has gone "
                   "vacuous — fix the scan rather than deleting the rule",
    });
  }
  return result;
}

namespace {

const SourcePattern& ServiceForwardingHookPattern() {
  static const SourcePattern pattern(
      R"(\.[a-z_0-9]+\s*=\s*\[this\]\([^)]*\)\s*(?:->\s*[A-Za-z_0-9:<>]+\s*)?\{\s*(?:return\s+)?(?:Make[A-Za-z0-9_]*(?:Service|Coordinator)\(\)|[a-z_0-9]+_service_)\.[^;{}]*;\s*\})");
  return pattern;
}

}

RuleResult CheckGitGathersRunOnTheGatherWorker(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "a git gather runs on the gather worker, never on a file reader";
  result.hard_fail = true;
  const std::filesystem::path workspace_dir = repo_root / "src/workspace";
  if (!RequireRuleTarget(result, workspace_dir)) {
    return result;
  }
  const SourcePattern definition(R"(\brun_off_shell_thread\s*=\s*\[)");
  const SourcePattern gather_post(R"(\bgathers\s*\.\s*Begin\s*\()");
  const SourcePattern reader_post(R"(\b(?:reads|compare_builds)\s*\.\s*Begin\s*\()");
  std::size_t definitions = 0;
  for (const std::filesystem::path& path : SourceFilesUnder(workspace_dir)) {
    const std::string text = ReadText(path);
    const std::vector<bool> is_code = BuildCodeMask(text);
    for (auto match = SourceMatchIterator(text.begin(), text.end(), definition); match != SourceMatchIterator();
         ++match) {
      const auto at = static_cast<std::size_t>(match->position());
      if (at < is_code.size() && !is_code[at]) {
        continue;
      }
      ++definitions;
      const std::size_t open = text.find('{', at);
      const std::optional<std::string> body =
          open == std::string::npos ? std::nullopt : ExtractBraceDelimitedBody(text, open);
      if (!body.has_value() || !Search(*body, gather_post) || Search(*body, reader_post)) {
        result.violations.push_back(Violation{
            .path = path,
            .line = LineNumberAt(text, at),
            .message = "run_off_shell_thread posts its git gather to file_io_.gathers, which cancels by project: "
                       "on the one file reader a gather holds every file open behind it for each git call it has "
                       "left (soak 7ff52075dc30)",
        });
      }
    }
  }
  if (definitions == 0) {
    result.missing_targets.push_back(Violation{
        .path = workspace_dir,
        .line = 1,
        .message = "found no `run_off_shell_thread = [` under src/workspace; this rule now scans nothing and cannot fail",
    });
  }
  return result;
}

RuleResult CheckReadWorkerStepsOwnWhatTheyTouch(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "a read's worker step owns what it touches: closing a project does not wait for it";
  result.hard_fail = true;
  const std::filesystem::path workspace_dir = repo_root / "src/workspace";
  if (!RequireRuleTarget(result, workspace_dir)) {
    return result;
  }
  const SourcePattern worker_step(R"(\.on_worker\s*=\s*\[([^\]]*)\])");
  const SourcePattern borrows(R"((?:^|,)\s*(?:this\b|\*this\b|&)|=\s*&)");
  std::size_t steps = 0;
  for (const std::filesystem::path& path : SourceFilesUnder(workspace_dir)) {
    const std::string text = ReadText(path);
    const std::vector<bool> is_code = BuildCodeMask(text);
    for (auto match = SourceMatchIterator(text.begin(), text.end(), worker_step); match != SourceMatchIterator();
         ++match) {
      const auto at = static_cast<std::size_t>(match->position());
      if (at < is_code.size() && !is_code[at]) {
        continue;
      }
      ++steps;
      if (Search((*match)[1].str(), borrows)) {
        result.violations.push_back(Violation{
            .path = path,
            .line = LineNumberAt(text, at),
            .message = "an on_worker step captures this, a reference or an address: a project is closed while its "
                       "reads are still on the reader thread, so the step holds what it uses by value or by "
                       "shared ownership (soak 049ca74b0cee)",
        });
      }
    }
  }
  if (steps == 0) {
    result.missing_targets.push_back(Violation{
        .path = workspace_dir,
        .line = 1,
        .message = "found no `.on_worker = [` under src/workspace; this rule now scans nothing and cannot fail",
    });
  }
  const std::filesystem::path request = workspace_dir / "git/CompareTabLoad.h";
  if (Search(ReadRuleTarget(result, request), SourcePattern(R"(ProcessLauncher\s*\*)"))) {
    result.violations.push_back(Violation{
        .path = request,
        .line = 1,
        .message = "a compare load runs git on the reader thread after its project may have closed: the request "
                   "holds its launcher as a shared_ptr, never a raw pointer",
    });
  }
  return result;
}

RuleResult CheckRedrawHooksAreRequestFrame(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "a hook that asks for a repaint is request_frame, never a per-surface request_*redraw";
  result.hard_fail = true;
  const std::filesystem::path workspace_dir = repo_root / "src/workspace";
  const SourcePattern alias(R"(std::function<void\(\)>\s+request_[a-z_0-9]*redraw\s*;)");
  const SourcePattern request_frame(R"(std::function<void\(\)>\s+request_frame\s*;)");
  bool saw_request_frame = false;
  static constexpr std::array<std::string_view, 2> kHeaders = {".h", ".inc"};
  for (const std::filesystem::path& path : SourceFilesUnder(workspace_dir, kHeaders)) {
    const std::string text = ReadText(path);
    saw_request_frame = saw_request_frame || CodeMaskedPatternAppears(text, request_frame);
    AppendCodeMaskRegexViolations(
        result, path, text, alias,
        "under derived damage a change asks for a frame and the prepared surfaces derive the "
        "repaint; name the hook request_frame (or use the struct's existing one)");
  }
  if (!saw_request_frame) {
    result.missing_targets.push_back(Violation{
        .path = workspace_dir,
        .line = 1,
        .message = "found no `std::function<void()> request_frame;` under src/workspace; this "
                   "rule now scans nothing it can recognise and cannot fail",
    });
  }
  return result;
}

std::size_t CountServiceForwardingHooks(const std::filesystem::path& repo_root,
                                        std::vector<Violation>* where) {
  std::size_t count = 0;
  for (const std::filesystem::path& path : SourceFilesUnder(repo_root / "src/workspace")) {
    count += CodeMaskedMatchCount(ReadText(path), ServiceForwardingHookPattern(), where, path);
  }
  return count;
}

RuleResult CheckFactoryHooksDoNotForwardToServicesAtCap(const std::filesystem::path& repo_root,
                                                        std::size_t cap) {
  RuleResult result;
  result.label = "Make* factories wire no new one-line hooks that only forward to a service";
  result.hard_fail = true;
  if (!RequireRuleTarget(result, repo_root / "src/workspace")) {
    return result;
  }
  std::vector<Violation> sites;
  CountServiceForwardingHooks(repo_root, &sites);
  const SourcePattern any_factory(R"(WorkspaceShell::Make[A-Za-z0-9_]*\()");
  bool saw_factory = false;
  for (const std::filesystem::path& path : SourceFilesUnder(repo_root / "src/workspace")) {
    saw_factory = saw_factory || CodeMaskedPatternAppears(ReadText(path), any_factory);
  }
  if (!saw_factory) {
    result.missing_targets.push_back(Violation{
        .path = repo_root / "src/workspace",
        .line = 1,
        .message = "found no WorkspaceShell::Make* factory; this rule now scans nothing",
    });
    return result;
  }
  RequireCountAtCap(result, repo_root / "src/workspace", std::move(sites),
                    {.cap = cap,
                     .noun = "service-forwarding hooks",
                     .advice = "give the coordinator a Services struct holding the service and call it directly "
                               "(KeyInputCoordinator is the model), then lower the cap"});
  return result;
}

RuleResult CheckFactoryHooksDoNotForwardToServices(const std::filesystem::path& repo_root) {
  return CheckFactoryHooksDoNotForwardToServicesAtCap(repo_root, kMaxServiceForwardingHooks);
}

namespace {

const SourcePattern& GitEntryPointCallPattern() {
  static const SourcePattern pattern(
      R"(\bproject::(?:ReadGitFileAtCommit|CollectGit[A-Za-z]+|RunGit[A-Za-z]+|GitMetadataFor|Git(?:Stage|Unstage|Discard)[A-Za-z]*)\s*\()");
  return pattern;
}

constexpr std::array<std::string_view, 3> kGitWorkerTranslationUnits = {
    "src/workspace/git/CompareTabLoad.cpp",
    "src/workspace/git/GitOperationService.cpp",
    "src/workspace/git/ReviewSessionCoordinator.cpp",
};

}

std::size_t CountShellThreadGitCalls(const std::filesystem::path& repo_root, std::vector<Violation>* where) {
  std::size_t count = 0;
  for (const std::filesystem::path& path : SourceFilesUnder(repo_root / "src/workspace")) {
    const std::string relative = path.lexically_relative(repo_root).generic_string();
    if (std::find(kGitWorkerTranslationUnits.begin(), kGitWorkerTranslationUnits.end(), relative) !=
        kGitWorkerTranslationUnits.end()) {
      continue;
    }
    count += CodeMaskedMatchCount(ReadText(path), GitEntryPointCallPattern(), where, path);
  }
  return count;
}

RuleResult CheckWorkspaceGitCallsRatchetDownAtCap(const std::filesystem::path& repo_root, std::size_t cap) {
  RuleResult result;
  result.label = "workspace code outside the git worker units calls git no more often than the cap";
  result.hard_fail = true;
  for (const std::string_view unit : kGitWorkerTranslationUnits) {
    if (!RequireRuleTarget(result, repo_root / unit)) {
      return result;
    }
  }
  std::size_t worker_calls = 0;
  for (const std::string_view unit : kGitWorkerTranslationUnits) {
    worker_calls += CodeMaskedMatchCount(ReadText(repo_root / unit), GitEntryPointCallPattern(), nullptr,
                                         repo_root / unit);
  }
  if (worker_calls == 0) {
    result.missing_targets.push_back(Violation{
        .path = repo_root / kGitWorkerTranslationUnits[0],
        .line = 1,
        .message = "the git worker units call no git entry point; the pattern no longer matches them",
    });
    return result;
  }
  std::vector<Violation> sites;
  CountShellThreadGitCalls(repo_root, &sites);
  RequireCountAtCap(result, repo_root / "src/workspace", std::move(sites),
                    {.cap = cap,
                     .noun = "git calls outside the worker units",
                     .advice = "run the read on the reader thread (FileReadService, as git/CompareTabLoad does) or a "
                               "ProjectBackgroundExecutor dispatch, then lower the cap"});
  return result;
}

RuleResult CheckWorkspaceGitCallsRatchetDown(const std::filesystem::path& repo_root) {
  return CheckWorkspaceGitCallsRatchetDownAtCap(repo_root, kMaxShellThreadGitCalls);
}

namespace {

constexpr std::string_view kClosedContentHeader = "src/workspace/services/ClosedTabHeapRelease.h";

constexpr std::array<std::string_view, 9> kClosedContentMemberTypes = {
    "editor::TextViewport",
    "std::unique_ptr<editor::FoldingModel>",
    "compare::CompareModel",
    "compare::ComparePresentationModel",
    "compare::MergeModel",
    "DiffWrapLayout",
    "SurfaceTokenWindow",
    "util::LargeVector<std::uint32_t>",
    "compare::CompareTextBuffer",
};

constexpr std::array<std::string_view, 16> kClosedContentTypeHeaders = {
    "src/editor/TextViewport.h",
    "src/editor/TextViewportMemberPolicies.h",
    "src/editor/TextViewportUndoHistory.h",
    "src/editor/TextLayoutCache.h",
    "src/editor/TextBuffer.h",
    "src/editor/PieceTree.h",
    "src/editor/LineBlob.h",
    "src/editor/SyntaxHighlighter.h",
    "src/editor/FoldingModel.h",
    "src/compare/CompareModel.h",
    "src/compare/ComparePresentationModel.h",
    "src/compare/MergeModel.h",
    "src/workspace/DiffWrapLayout.h",
    "src/workspace/state/SurfaceTokenWindow.h",
    "src/util/LargeBlockPool.h",
    "src/util/OwnedText.h",
};

const SourcePattern& ThreadBoundMemberPattern() {
  static const SourcePattern pattern(
      R"(std::function\s*<|\bSDL_(?:Texture|Surface|Renderer|Window)\b|\bTTF_|std::j?thread\b|std::weak_ptr\b|\bWorkspaceShell\b|\b[A-Za-z_0-9]*(?:Service|Coordinator|Registry|Executor)\s*[&*])");
  return pattern;
}

}

RuleResult CheckClosedContentHoldsOnlyInertBuffers(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "the content a close hands to a worker is buffers that only free memory";
  result.hard_fail = true;
  const std::filesystem::path header = repo_root / kClosedContentHeader;
  if (!RequireRuleTarget(result, header)) {
    return result;
  }
  const std::string text = ReadRuleTarget(result, header);
  const std::size_t declared = text.find("struct ClosedContent {");
  const std::size_t closes = declared == std::string::npos ? std::string::npos : text.find("};", declared);
  if (closes == std::string::npos) {
    result.missing_targets.push_back(Violation{
        .path = header, .line = 0, .message = "ClosedTabHeapRelease.h declares no struct ClosedContent; the rule scans nothing"});
    return result;
  }
  const SourcePattern member(R"(^\s*std::vector<(.+)>\s+[a-z_0-9]+;\s*$)");
  std::size_t members = 0;
  std::size_t line_start = text.find('\n', declared) + 1;
  while (line_start < closes) {
    const std::size_t line_end = std::min(text.find('\n', line_start), closes);
    const std::string line = text.substr(line_start, line_end - line_start);
    SourceMatch match;
    const bool blank = line.find_first_not_of(" \t") == std::string::npos;
    const bool listed = match.Find(line, member, 0) &&
                        std::find(kClosedContentMemberTypes.begin(), kClosedContentMemberTypes.end(),
                                  match[1].str()) != kClosedContentMemberTypes.end();
    if (listed) {
      ++members;
    } else if (!blank) {
      result.violations.push_back(Violation{
          .path = header,
          .line = LineNumberAt(text, line_start),
          .message = "ClosedContent holds something that is not a vector of a listed buffer type: it is destroyed on "
                     "a worker thread, so it may own only what frees memory and nothing else. Detach anything else "
                     "on the shell thread, or audit the type and list it in kClosedContentMemberTypes with its "
                     "headers."});
    }
    line_start = line_end + 1;
  }
  if (members == 0) {
    result.missing_targets.push_back(
        Violation{.path = header, .line = 0, .message = "ClosedContent has no member the rule recognises"});
  }
  const std::size_t posted = text.find("executor.Post(");
  const std::size_t posted_end = posted == std::string::npos ? std::string::npos : text.find(");\n", posted);
  if (posted_end == std::string::npos) {
    result.missing_targets.push_back(Violation{
        .path = header, .line = 0, .message = "ClosedTabHeapRelease.h no longer posts to the executor; the rule guards nothing"});
  } else if (text.substr(posted, posted_end - posted).find("TabEntry") != std::string::npos) {
    result.violations.push_back(Violation{
        .path = header,
        .line = LineNumberAt(text, posted),
        .message = "the posted release owns a TabEntry: hand the worker a ClosedContent, the tab stays on the shell thread"});
  }
  for (const std::string_view relative : kClosedContentTypeHeaders) {
    const std::filesystem::path type_header = repo_root / relative;
    if (!RequireRuleTarget(result, type_header)) {
      continue;
    }
    AppendCodeMaskRegexViolations(
        result, type_header, ReadRuleTarget(result, type_header), ThreadBoundMemberPattern(),
        "a type a closed tab hands to a worker names a callback, an SDL or font object, a thread, a weak pointer, the "
        "shell or a service: its destructor would run off the shell thread. Keep that out of the type, or take the "
        "type out of ClosedContent.");
  }
  return result;
}

void RunClosedContentRuleFixtures() {
  TemporaryDirectory fixture;
  const std::filesystem::path& root = fixture.path();
  Expect(!CheckClosedContentHoldsOnlyInertBuffers(root).missing_targets.empty(),
         "a tree without the hand-over header must report a missing target");
  for (const std::string_view relative : kClosedContentTypeHeaders) {
    WriteFile(root / relative, "struct Buffers { std::vector<int> rows; };\n");
  }
  const std::filesystem::path header = root / kClosedContentHeader;
  const std::string posted = "inline void Release(Executor& executor, ClosedContent content) {\n"
                             "  executor.Post([release = std::make_shared<ClosedContentRelease>(std::move(content))]() "
                             "mutable { release.reset(); });\n}\n";
  WriteFile(header, "struct ClosedContent {\n  std::vector<editor::TextViewport> viewports;\n"
                    "  std::vector<util::LargeVector<std::uint32_t>> line_rows;\n};\n" + posted);
  const RuleResult inert = CheckClosedContentHoldsOnlyInertBuffers(root);
  Expect(inert.violations.empty() && inert.missing_targets.empty(), "listed buffers handed in a ClosedContent pass");
  WriteFile(header, "struct ClosedContent {\n  std::vector<editor::TextViewport> viewports;\n"
                    "  std::vector<TabEntry> tabs;\n  std::function<void()> on_released;\n};\n" + posted);
  Expect(CheckClosedContentHoldsOnlyInertBuffers(root).violations.size() == 2,
         "a tab and a callback inside the handed content must each be flagged");
  WriteFile(header, "struct ClosedContent {\n  std::vector<editor::TextViewport> viewports;\n};\n"
                    "inline void Release(Executor& executor, std::vector<TabEntry> closed) {\n"
                    "  executor.Post([content = std::make_shared<std::vector<TabEntry>>(std::move(closed))]() mutable "
                    "{ content.reset(); });\n}\n");
  Expect(CheckClosedContentHoldsOnlyInertBuffers(root).violations.size() == 1,
         "posting the tabs themselves must be flagged");
  WriteFile(header, "struct ClosedContent {\n  std::vector<editor::TextViewport> viewports;\n};\n" + posted);
  WriteFile(root / "src/editor/TextViewport.h",
            "class TextViewport {\n  std::function<void()> on_change_;\n  SDL_Texture* preview_ = nullptr;\n"
            "  LspService& lsp_;\n};\n");
  Expect(CheckClosedContentHoldsOnlyInertBuffers(root).violations.size() == 3,
         "a callback, a texture and a service reference in a handed type must each be flagged");
  WriteFile(root / "src/editor/TextViewport.h", "class TextViewport {\n  // std::function<void()> was here\n};\n");
  WriteFile(header, "struct Other {};\n");
  Expect(!CheckClosedContentHoldsOnlyInertBuffers(root).missing_targets.empty(),
         "a header that declares no ClosedContent must report a missing target, not pass");
}

void RunServiceDirectionRuleFixtures() {
  TemporaryDirectory fixture;
  const std::filesystem::path& root = fixture.path();
  std::filesystem::create_directories(root / "src/workspace");
  const auto header = root / "src/workspace/Ops.h";
  const auto factory = root / "src/workspace/Factory.cpp";

  WriteFile(header, "struct Ops {\n  std::function<void()> request_frame;\n"
                    "  std::function<void()> request_sidebar_redraw;\n};\n");
  Expect(CheckRedrawHooksAreRequestFrame(root).violations.size() == 1,
         "the redraw rule must flag a per-surface request_*_redraw hook");
  WriteFile(header, "struct Ops {\n  std::function<void()> request_frame;\n"
                    "  std::function<void(int)> request_sidebar_redraw_for;\n};\n"
                    "// std::function<void()> request_window_redraw;\n");
  Expect(CheckRedrawHooksAreRequestFrame(root).violations.empty(),
         "request_frame, a hook with arguments and a comment are not aliases");
  WriteFile(header, "struct Ops {};\n");
  Expect(!CheckRedrawHooksAreRequestFrame(root).missing_targets.empty(),
         "a tree with no request_frame hook must report a missing target, not pass");

  const auto runner = root / "src/workspace/Runner.cpp";
  WriteFile(runner, "void F() {\n  const auto run_off_shell_thread = [this](Gather gather, Apply apply) {\n"
                    "    file_io_.reads.Begin({.on_worker = std::move(gather), .read_path = false});\n  };\n}\n");
  Expect(CheckGitGathersRunOnTheGatherWorker(root).violations.size() == 1,
         "the gather rule must flag a runner that posts to the file reader");
  WriteFile(runner, "void F() {\n  const auto run_off_shell_thread = [this](Gather gather, Apply apply) {\n"
                    "    file_io_.gathers.Begin(std::move(gather), [apply] { apply(); });\n  };\n"
                    "  file_io_.reads.Begin({.path = path});\n}\n");
  Expect(CheckGitGathersRunOnTheGatherWorker(root).violations.empty(),
         "a runner on the gather worker passes, and a true file read elsewhere is not its business");
  WriteFile(runner, "void F() {\n  file_io_.gathers.Begin(std::move(gather), apply);\n}\n");
  Expect(!CheckGitGathersRunOnTheGatherWorker(root).missing_targets.empty(),
         "a tree with no runner must report a missing target, not pass");
  std::filesystem::remove(runner);

  const auto reader = root / "src/workspace/Reader.cpp";
  const auto load_request = root / "src/workspace/git/CompareTabLoad.h";
  WriteFile(load_request, "struct CompareTabLoadRequest {\n  std::shared_ptr<const platform::ProcessLauncher> launcher;\n};\n");
  WriteFile(reader, "void F() {\n  reads.Begin({.on_worker = [this, path](std::string&) { Use(path); }});\n"
                    "  reads.Begin({.on_worker = [&](std::string&) { Use(path); }});\n"
                    "  reads.Begin({.on_worker = [path, launcher = &state.launcher()](std::string&) { Use(path); }});\n"
                    "  reads.Begin({.on_worker = [path, &state](std::string&) { Use(path); }});\n}\n");
  Expect(CheckReadWorkerStepsOwnWhatTheyTouch(root).violations.size() == 4,
         "the worker-step rule must flag this, a default reference capture, an address and a named reference");
  WriteFile(reader, "void F() {\n  reads.Begin({.on_worker = [loaded, path, launcher = std::move(launcher)](std::string& bytes) "
                    "{ loaded->Adopt(path, bytes); },\n"
                    "               .on_complete = [this, &search](Completion done) { Apply(done); }});\n"
                    "  // .on_worker = [this](std::string&) {}\n}\n");
  Expect(CheckReadWorkerStepsOwnWhatTheyTouch(root).violations.empty(),
         "a step that owns its captures passes; on_complete runs on the shell thread and a comment is not a step");
  WriteFile(load_request, "struct CompareTabLoadRequest {\n  const platform::ProcessLauncher* launcher = nullptr;\n};\n");
  Expect(CheckReadWorkerStepsOwnWhatTheyTouch(root).violations.size() == 1,
         "the worker-step rule must flag a compare load request that borrows its launcher");
  std::filesystem::remove(load_request);
  Expect(!CheckReadWorkerStepsOwnWhatTheyTouch(root).missing_targets.empty(),
         "a tree without the compare load request must report a missing target, not pass");
  WriteFile(load_request, "struct CompareTabLoadRequest {};\n");
  WriteFile(reader, "void F() {}\n");
  Expect(!CheckReadWorkerStepsOwnWhatTheyTouch(root).missing_targets.empty(),
         "a tree with no worker step must report a missing target, not pass");
  std::filesystem::remove(reader);
  std::filesystem::remove(load_request);

  WriteFile(factory,
            "Coord& WorkspaceShell::MakeCoord() {\n"
            "  return Coord(Ops{\n"
            "      .close = [this]() { MakeSidebarService().Close(); },\n"
            "      .pick = [this](int d) { return quick_pick_service_.Move(d); },\n"
            "      .work = [this]() { if (Ready()) { MakeSidebarService().Close(); } },\n"
            "      .own = [this]() { ShellOwnWork(); },\n"
            "  });\n"
            "}\n"
            "const char* kDoc = \".x = [this]() { MakeSidebarService().Close(); }\";\n");
  Expect(CountServiceForwardingHooks(root, nullptr) == 2,
         "only one-line forwards into a service count; real bodies, shell calls and strings do not");
  Expect(CheckFactoryHooksDoNotForwardToServicesAtCap(root, 2).violations.empty(),
         "a count at the cap passes");
  Expect(CheckFactoryHooksDoNotForwardToServicesAtCap(root, 3).violations.size() == 1,
         "a cap left above the count fails, so it is lowered with the count");
  Expect(CheckFactoryHooksDoNotForwardToServicesAtCap(root, 1).violations.size() == 2,
         "a count above the cap fails and names every site");
  WriteFile(factory, "void Free() {}\n");
  Expect(!CheckFactoryHooksDoNotForwardToServicesAtCap(root, 0).missing_targets.empty(),
         "a tree with no Make* factory must report a missing target, not pass");

  Expect(!CheckWorkspaceGitCallsRatchetDownAtCap(root, 0).missing_targets.empty(),
         "a tree without the git worker units must report a missing target, not pass");
  std::filesystem::create_directories(root / "src/workspace/git");
  for (const std::string_view unit : kGitWorkerTranslationUnits) {
    WriteFile(root / unit, "void Work() { auto a = project::ReadGitFileAtCommit(root, launcher, path, ref); }\n");
  }
  WriteFile(factory,
            "void Open() {\n"
            "  auto a = project::ReadGitFileAtCommit(root, launcher, path, ref);\n"
            "  auto b = project::CollectGitBranches(root, launcher);\n"
            "  if (!project::GitStagePath(root, launcher, path)) {}\n"
            "  std::function<project::GitOperationReport()> work;\n"
            "}\n"
            "const char* kDoc = \"project::ReadGitFileAtCommit(\";\n");
  Expect(CountShellThreadGitCalls(root, nullptr) == 3,
         "git entry-point calls outside the worker units count; types, strings and worker units do not");
  Expect(CheckWorkspaceGitCallsRatchetDownAtCap(root, 3).violations.empty(), "a count at the cap passes");
  Expect(CheckWorkspaceGitCallsRatchetDownAtCap(root, 2).violations.size() == 3,
         "a count above the cap fails and names every site");
}

void RunExecutorPostThenFutureGetRuleFixtures() {
  TemporaryDirectory fixture;
  const std::filesystem::path& root = fixture.path();
  std::filesystem::create_directories(root / "src/workspace");
  WriteFile(root / "src/workspace/Bad.cpp",
            "int F(){ auto p = std::make_shared<std::promise<int>>();\n"
            "  auto f = p->get_future();\n"
            "  executor.Post([p]{ p->set_value(1); });\n"
            "  return f.get(); }\n");
  Expect(CheckNoExecutorPostThenFutureGetInWorkspace(root).violations.size() == 1,
         "the post-then-wait rule must flag a future handed to another thread, whatever the executor");
  WriteFile(root / "src/workspace/Bad.cpp",
            "void F(){ project_background_executor_.Post([]{ Work(); }); }\n"
            "void G(){ Use(pane.get()); }\n"
            "const char* kDoc = \"get_future()\";\n");
  Expect(CheckNoExecutorPostThenFutureGetInWorkspace(root).violations.empty(),
         "the post-then-wait rule must accept a fire-and-forget Post, an unrelated .get(), and string text");
}

}
