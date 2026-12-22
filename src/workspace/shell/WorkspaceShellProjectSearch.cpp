#include "project/FileWriteGate.h"
#include "workspace/shell/WorkspaceShell.h"

#include "workspace/ProjectSearchLiveHits.h"
#include "workspace/ProjectSearchPanelLayout.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <unordered_set>
#include <vector>

#include "platform/Filesystem.h"
#include "project/GlobMatch.h"
#include "workspace/WorkspaceProjectSearchPresentation.h"
#include "workspace/render/WorkspaceShellRenderPrimitives.h"
#include "workspace/WorkspaceTextSearch.h"
#include "workspace/registries/WorkspaceSidebarRegistry.h"
#include "util/PerformanceCounters.h"
#include "util/TextFileIO.h"

namespace microide::workspace {

using project::kMaxProjectSearchResults;

namespace {

ProjectReplaceOutcome RunProjectReplace(const std::filesystem::path& root,
                                        const std::vector<std::filesystem::path>& files,
                                        const std::unordered_set<std::string>& dirty_open,
                                        const std::string& query,
                                        const std::string& replace_text, bool case_sensitive,
                                        const util::CompiledRegex* regex,
                                        std::size_t aggregate_cap_bytes,
                                        project::FileWriteGate& gate) {
  ProjectReplaceOutcome outcome;
  struct Buffered {
    std::filesystem::path relative_path;
    std::filesystem::path absolute_path;
    std::string content;
    util::FileSignature read_as;
    std::size_t replacements = 0;
  };
  std::vector<Buffered> pending;
  std::size_t aggregate_bytes = 0;

  util::AddPerformanceCounter(util::PerfCounterId::SearchProjectReplaceCandidateFiles,
                              files.size());

  for (const auto& relative_path : files) {
    const std::filesystem::path absolute_path = (root / relative_path).lexically_normal();
    std::string content;
    util::AddPerformanceCounter(util::PerfCounterId::SearchProjectReplaceFilesRead);
    bool had_utf8_bom = false;
    const util::FileSignature read_as = util::StatFileSignature(absolute_path);
    if (!util::ReadFileForTextSearch(absolute_path, content, util::kMaxSearchFileBytes, &had_utf8_bom)) {
      continue;
    }
    std::size_t replacements = 0;
    if (regex != nullptr) {
      const std::optional<std::size_t> count =
          ReplaceRegexMatchesInText(content, *regex, replace_text);
      if (!count.has_value()) {
        outcome.status = ProjectReplaceOutcome::Status::InvalidReplacement;
        return outcome;
      }
      replacements = *count;
    } else {
      replacements = ReplaceLiteralMatchesInText(content, query, replace_text, case_sensitive);
    }
    if (replacements == 0) {
      continue;
    }
    if (dirty_open.count(absolute_path.string()) != 0) {
      outcome.status = ProjectReplaceOutcome::Status::BlockedByDirty;
      outcome.blocked_relative_path = relative_path.generic_string();
      return outcome;
    }
    aggregate_bytes += content.size();
    if (aggregate_bytes > aggregate_cap_bytes) {
      outcome.status = ProjectReplaceOutcome::Status::CapExceeded;
      return outcome;
    }
    if (had_utf8_bom) {
      content.insert(0, util::kUtf8Bom);
    }
    pending.push_back(Buffered{.relative_path = relative_path,
                               .absolute_path = absolute_path,
                               .content = std::move(content),
                               .read_as = read_as,
                               .replacements = replacements});
  }

  if (pending.empty()) {
    outcome.status = ProjectReplaceOutcome::Status::NothingToDo;
    return outcome;
  }

  outcome.status = ProjectReplaceOutcome::Status::Applied;
  outcome.written.reserve(pending.size());
  for (auto& buffered : pending) {
    const project::FileWriteGate::Result written =
        gate.WriteText(buffered.absolute_path, buffered.content, project::WriteExpectation::Seen({buffered.read_as}));
    if (!written.ok) {
      if (outcome.failed_write_count++ == 0) {
        outcome.first_write_failure = buffered.relative_path.generic_string() + ": " +
                                      util::DescribeWriteError(written.error);
      }
      continue;
    }
    outcome.written.push_back(ProjectReplaceOutcome::WrittenFile{
        .relative_path = std::move(buffered.relative_path),
        .absolute_path = std::move(buffered.absolute_path),
        .replacements = buffered.replacements});
  }
  return outcome;
}

struct ReplaceSpec {
  std::string query;
  std::string replace_text;
  bool case_sensitive = false;
  const util::CompiledRegex* regex = nullptr;
};

std::vector<std::filesystem::path> ProjectReplaceCandidateFiles(const ProjectSearchState& ps,
                                                                const project::FileIndex& index,
                                                                bool results_cover_all_matches) {
  std::vector<std::filesystem::path> files;
  if (results_cover_all_matches) {
    files.reserve(ps.results.size());
    for (const auto& result : ps.results) {
      if (files.empty() || files.back() != result.relative_path) {
        files.push_back(result.relative_path);
      }
    }
  } else {
    const project::FilePathSnapshot snapshot = index.SnapshotPathsWithVersion(
        ps.options.show_hidden ? project::ProjectFileScanMode::IncludeHidden
                               : project::ProjectFileScanMode::ExcludeHidden);
    if (snapshot.files) {
      files.reserve(snapshot.files->size());
      for (const std::string& text : *snapshot.files) {
        files.emplace_back(text);
      }
    }
  }
  const project::GlobSet include_globs = project::GlobSet::Parse(ps.include_globs.text());
  const project::GlobSet exclude_globs = project::GlobSet::Parse(ps.exclude_globs.text());
  if (!include_globs.empty() || !exclude_globs.empty()) {
    std::erase_if(files, [&](const std::filesystem::path& relative_path) {
      const std::string text = relative_path.generic_string();
      return (!include_globs.empty() && !include_globs.Matches(text)) ||
             (!exclude_globs.empty() && exclude_globs.Matches(text));
    });
  }
  return files;
}

CodeActionEdit MinimalReplacementEdit(const std::filesystem::path& path,
                                      const std::string& original,
                                      const std::string& content) {
  std::size_t prefix = 0;
  const std::size_t shorter = std::min(original.size(), content.size());
  while (prefix < shorter && original[prefix] == content[prefix]) {
    ++prefix;
  }
  std::size_t suffix = 0;
  while (suffix < shorter - prefix &&
         original[original.size() - 1 - suffix] == content[content.size() - 1 - suffix]) {
    ++suffix;
  }
  const auto position_of = [&original](std::size_t offset) {
    const std::string_view before = std::string_view(original).substr(0, offset);
    const std::size_t newline = before.rfind('\n');
    return editor::TextPosition{
        static_cast<std::size_t>(std::count(before.begin(), before.end(), '\n')),
        newline == std::string_view::npos ? offset : offset - newline - 1};
  };
  return CodeActionEdit{
      .path = path,
      .range = {position_of(prefix), position_of(original.size() - suffix)},
      .new_text = content.substr(prefix, content.size() - suffix - prefix),
  };
}

struct DirtyBufferReplacement {
  struct KeptCaret {
    editor::TextViewport* viewport = nullptr;
    std::size_t line = 0;
    std::size_t column = 0;
  };
  std::vector<CodeActionEdit> edits;
  std::vector<KeptCaret> carets;
  std::unordered_set<std::string> handled;
  std::unordered_set<std::string> dirty_elsewhere;
  std::size_t replacements = 0;
  bool invalid_replacement = false;
};

DirtyBufferReplacement ReplaceInDirtyBuffers(std::vector<EditorGroup>& groups,
                                             const std::filesystem::path& root,
                                             const std::vector<std::filesystem::path>& files,
                                             const ReplaceSpec& spec) {
  DirtyBufferReplacement out;
  std::unordered_set<std::string> candidates;
  for (const std::filesystem::path& relative_path : files) {
    candidates.insert((root / relative_path).lexically_normal().string());
  }
  for (EditorGroup& group : groups) {
    for (TabEntry& tab : group.open_tabs) {
      if (tab.kind != TabEntry::Kind::Editor || !tab.editor_state.has_value() ||
          !tab.editor_state->viewport.dirty()) {
        continue;
      }
      std::string key = tab.path.lexically_normal().string();
      if (candidates.count(key) == 0) {
        out.dirty_elsewhere.insert(std::move(key));
        continue;
      }
      if (!out.handled.insert(std::move(key)).second) {
        continue;
      }
      editor::TextViewport& viewport = tab.editor_state->viewport;
      std::string original;
      viewport.lines().AppendWholeText(original);
      std::string content = original;
      std::size_t count = 0;
      if (spec.regex != nullptr) {
        const std::optional<std::size_t> replaced =
            ReplaceRegexMatchesInText(content, *spec.regex, spec.replace_text);
        if (!replaced.has_value()) {
          out.invalid_replacement = true;
          return out;
        }
        count = *replaced;
      } else {
        count = ReplaceLiteralMatchesInText(content, spec.query, spec.replace_text,
                                            spec.case_sensitive);
      }
      if (count == 0) {
        continue;
      }
      out.edits.push_back(MinimalReplacementEdit(tab.path, original, content));
      out.carets.push_back({&viewport, viewport.cursor_line(), viewport.cursor_column()});
      out.replacements += count;
    }
  }
  return out;
}

void RestoreKeptCarets(const std::vector<DirtyBufferReplacement::KeptCaret>& carets) {
  for (const DirtyBufferReplacement::KeptCaret& caret : carets) {
    editor::TextViewport& viewport = *caret.viewport;
    if (viewport.lines().LineCount() > 0) {
      const std::size_t line = std::min(caret.line, viewport.lines().LineCount() - 1);
      viewport.MoveCursorTo(line, std::min(caret.column, viewport.lines().LineLength(line)));
    }
  }
}

void SortProjectSearchResults(std::vector<project::ProjectSearchResult>& results) {
  std::sort(results.begin(), results.end(),
            [](const project::ProjectSearchResult& lhs, const project::ProjectSearchResult& rhs) {
              if (lhs.file_index != rhs.file_index) {
                return lhs.file_index < rhs.file_index;
              }
              if (lhs.line != rhs.line) {
                return lhs.line < rhs.line;
              }
              return lhs.column < rhs.column;
            });
}

void AppendProjectSearchUpdate(ProjectSearchState& search, project::ProjectSearchUpdate& update) {
  auto& shell_results = search.results;
  const bool had_selection = search.selected_index < shell_results.size();
  const std::size_t selected_file_index =
      had_selection ? shell_results[search.selected_index].file_index : 0;
  const std::size_t selected_line = had_selection ? shell_results[search.selected_index].line : 0;
  const std::size_t selected_column =
      had_selection ? shell_results[search.selected_index].column : 0;

  for (auto& result : update.results) {
    if (shell_results.size() >= kMaxProjectSearchResults) {
      search.truncated = true;
      break;
    }
    shell_results.push_back(std::move(result));
  }
  SortProjectSearchResults(shell_results);
  ++search.results_revision;

  if (had_selection) {
    for (std::size_t i = 0; i < shell_results.size(); ++i) {
      if (shell_results[i].file_index == selected_file_index &&
          shell_results[i].line == selected_line && shell_results[i].column == selected_column) {
        search.selected_index = i;
        break;
      }
    }
  }
  search.truncated = search.truncated || update.truncated;
}

void StageInPlaceRerunUpdate(ProjectSearchState& search, project::ProjectSearchUpdate& update) {
  for (auto& result : update.results) {
    if (search.staged_results.size() >= kMaxProjectSearchResults) {
      search.staged_truncated = true;
      break;
    }
    search.staged_results.push_back(std::move(result));
  }
  search.staged_truncated = search.staged_truncated || update.truncated;
  if (!update.finished) {
    return;
  }
  SortProjectSearchResults(search.staged_results);
  const project::ProjectSearchResult* selected =
      search.selected_index < search.results.size() ? &search.results[search.selected_index]
                                                    : nullptr;
  std::size_t next_selected = std::min(search.selected_index,
                                       search.staged_results.empty()
                                           ? std::size_t{0}
                                           : search.staged_results.size() - 1);
  if (selected != nullptr) {
    for (std::size_t i = 0; i < search.staged_results.size(); ++i) {
      const project::ProjectSearchResult& candidate = search.staged_results[i];
      if (candidate.line == selected->line && candidate.column == selected->column &&
          candidate.relative_path == selected->relative_path) {
        next_selected = i;
        break;
      }
    }
  }
  search.results = std::move(search.staged_results);
  search.staged_results.clear();
  search.selected_index = next_selected;
  search.truncated = search.staged_truncated;
  search.staged_truncated = false;
  search.rerun_in_place = false;
  ++search.results_revision;
}

}

void WorkspaceShell::RefreshProjectSearch(ProjectSearchRerun rerun) {
  StopProjectSearch();
  ProjectSearchState& search = context_.current_project_state.overlay.workflow.project_search;
  const bool in_place = rerun == ProjectSearchRerun::InPlace && !search.results.empty();
  search.searched_query.clear();
  if (!in_place) {
    search.results.clear();
    ++search.results_revision;
    search.selected_index = 0;
    search.truncated = false;
    if (ActiveSidebarMode() == SidebarMode::Search) {
      context_.current_project_state.sidebar.scroll_row = 0;
    } else if (const SidebarViewSpec* view = FindBuiltinSidebarView(SidebarMode::Search); view != nullptr) {
      ForgetParkedPlace(context_.current_project_state.sidebar, view->id);
    }
  }
  search.rerun_in_place = in_place;
  search.index_incomplete = false;
  search.error.clear();
  search.searched_files = 0;
  search.total_files = 0;
  search.total_matches = 0;
  search.searched_local_copy = false;

  if (context_.current_project_state.root.empty() || search.query.text().empty()) {
    search.rerun_in_place = false;
    ResetOverlayScroll();
    RequestPreparedFrame();
    return;
  }

  context_.current_project_state.overlay.workflow.project_search.running = true;
  const project::ProjectFileScanMode scan_mode =
      context_.current_project_state.overlay.workflow.project_search.options.show_hidden ? project::ProjectFileScanMode::IncludeHidden
                                                           : project::ProjectFileScanMode::ExcludeHidden;
  const project::FilePathSnapshot file_snapshot =
      context_.current_project_state.file_index.SnapshotPathsWithVersion(scan_mode);
  context_.current_project_state.overlay.workflow.project_search.index_incomplete =
      context_.current_project_state.file_index.truncated();
  util::AddPerformanceCounter(util::PerfCounterId::SearchProjectCandidateFilesFromIndex,
                              file_snapshot.files ? file_snapshot.files->size() : 0);
  project::ProjectSearchOptions options =
      context_.current_project_state.overlay.workflow.project_search.options;
  options.include_globs =
      context_.current_project_state.overlay.workflow.project_search.include_globs.text();
  options.exclude_globs =
      context_.current_project_state.overlay.workflow.project_search.exclude_globs.text();
  search.run_query = search.query.text();
  search.run_options = options;
  search.live_hits_document = nullptr;
  project_search_runtime_.Start(context_.current_project_state.root,
                                context_.current_project_state.overlay.workflow.project_search.query.text(),
                                std::move(options), file_snapshot.files,
                                project::ProjectSearchHostFor(context_.current_project_state.launcher()));
  if (!in_place) {
    ResetOverlayScroll();
  }
  RequestPreparedFrame();
}

void WorkspaceShell::StopProjectSearch() {
  project_search_runtime_.Stop();
  ProjectSearchState& search = context_.current_project_state.overlay.workflow.project_search;
  search.running = false;
  search.rerun_in_place = false;
  search.staged_results.clear();
  search.staged_truncated = false;
}

void WorkspaceShell::ConsumeProjectSearchUpdates() {
  ProjectSearchState& live_search = context_.current_project_state.overlay.workflow.project_search;
  for (LiveHits& live : project_search_runtime_.TakeLiveHits()) {
    const bool current = std::ranges::any_of(context_.current_project_state.editor_groups, [&](const EditorGroup& group) {
      return std::ranges::any_of(group.open_tabs, [&](const TabEntry& tab) {
        return tab.editor_state.has_value() && tab.editor_state->viewport.document_identity() == live.key.document &&
               tab.editor_state->viewport.content_revision() == live.key.content_revision;
      });
    });
    if (current && SpliceLiveHits(live_search, std::move(live),
                                  SearchCandidatesFrom(context_.current_project_state.file_index, live_search))) {
      RequestPreparedFrame();
    }
  }
  const std::optional<project::ProjectSearchUpdate> maybe_update =
      project_search_runtime_.ConsumeActiveUpdate();
  if (!maybe_update.has_value()) {
    return;
  }
  auto update = *maybe_update;

  auto& search = context_.current_project_state.overlay.workflow.project_search;
  if (search.rerun_in_place) {
    StageInPlaceRerunUpdate(search, update);
  } else {
    AppendProjectSearchUpdate(search, update);
  }
  if (update.total_files > 0) {
    context_.current_project_state.overlay.workflow.project_search.searched_files =
        update.searched_files;
    context_.current_project_state.overlay.workflow.project_search.total_files =
        update.total_files;
  }
  if (update.total_matches > 0) {
    context_.current_project_state.overlay.workflow.project_search.total_matches =
        update.total_matches;
  }
  if (!update.error.empty()) {
    context_.current_project_state.overlay.workflow.project_search.error = std::move(update.error);
  }
  if (update.finished) {
    context_.current_project_state.overlay.workflow.project_search.running = false;
    context_.current_project_state.overlay.workflow.project_search.searched_local_copy =
        update.searched_local_copy;
    context_.current_project_state.overlay.workflow.project_search.searched_query =
        context_.current_project_state.overlay.workflow.project_search.query.text();
    for (const EditorGroup& group : context_.current_project_state.editor_groups) {
      for (const TabEntry& tab : group.open_tabs) {
        if (tab.editor_state.has_value() && tab.editor_state->viewport.dirty()) {
          if (std::optional<LiveHitsRequest> request =
                  PrepareLiveHitsRequest(search, context_.current_project_state.root, tab.editor_state->viewport)) {
            project_search_runtime_.SearchDocument(std::move(*request));
          }
        }
      }
    }
  }
  RequestPreparedFrame();
}

void WorkspaceShell::BeginProjectSearchEdit(ProjectSearchEditField field) {
  auto& search = context_.current_project_state.overlay.workflow.project_search;
  search.edit_field = field;
  search.edit_buffer.SetText(ProjectSearchFieldEditor(search, field).text());
  search.editing = true;
  RequestPreparedFrame();
}

void WorkspaceShell::FlushProjectSearchEditField() {
  auto& search = context_.current_project_state.overlay.workflow.project_search;
  if (!search.editing) {
    return;
  }
  ProjectSearchFieldEditor(search, search.edit_field).SetText(search.edit_buffer.text());
}

void WorkspaceShell::CommitProjectSearchEdit() {
  auto& search = context_.current_project_state.overlay.workflow.project_search;
  search.editing = false;
  const ProjectSearchEditField field = search.edit_field;
  ProjectSearchFieldEditor(search, field).SetText(search.edit_buffer.text());
  if (field == ProjectSearchEditField::Replace) {
    RequestPreparedFrame();
    return;
  }
  RefreshProjectSearch();
}

void WorkspaceShell::CancelProjectSearchEdit() {
  auto& search = context_.current_project_state.overlay.workflow.project_search;
  search.edit_buffer.SetText(ProjectSearchFieldEditor(search, search.edit_field).text());
  search.editing = false;
  RequestPreparedFrame();
}

bool WorkspaceShell::ProjectSearchScopeExpanded() const {
  return context_.current_project_state.overlay.workflow.project_search.scope_expanded;
}

void WorkspaceShell::ToggleProjectSearchScopeExpanded() {
  auto& search = context_.current_project_state.overlay.workflow.project_search;
  search.scope_expanded = !search.scope_expanded;
  if (!search.scope_expanded && search.editing &&
      (search.edit_field == ProjectSearchEditField::Include ||
       search.edit_field == ProjectSearchEditField::Exclude)) {
    CommitProjectSearchEdit();
  }
  RequestPreparedFrame();
}

std::string_view WorkspaceShell::ProjectSearchCaseButtonLabel() const {
  switch (context_.current_project_state.overlay.workflow.project_search.options.case_mode) {
    case project::ProjectSearchCaseMode::Sensitive:
      return "Case";
    case project::ProjectSearchCaseMode::Insensitive:
      return "NoCase";
    case project::ProjectSearchCaseMode::Smart:
    default:
      return "Smart";
  }
}

bool WorkspaceShell::ProjectSearchCanReplaceAll() const {
  return !context_.current_project_state.overlay.workflow.project_search.query.text().empty();
}

bool WorkspaceShell::ProjectSearchReplaceCaseSensitive() const {
  switch (context_.current_project_state.overlay.workflow.project_search.options.case_mode) {
    case project::ProjectSearchCaseMode::Sensitive:
      return true;
    case project::ProjectSearchCaseMode::Insensitive:
      return false;
    case project::ProjectSearchCaseMode::Smart:
    default:
      return UsesCaseSensitiveLiteralMatch(context_.current_project_state.overlay.workflow.project_search.query.text());
  }
}

void WorkspaceShell::ToggleProjectSearchPatternMode() {
  FlushProjectSearchEditField();
  context_.current_project_state.overlay.workflow.project_search.options.pattern_mode =
      context_.current_project_state.overlay.workflow.project_search.options.pattern_mode ==
              project::ProjectSearchPatternMode::Literal
          ? project::ProjectSearchPatternMode::Regex
          : project::ProjectSearchPatternMode::Literal;
  RefreshProjectSearch();
  RequestPreparedFrame();
}

void WorkspaceShell::CycleProjectSearchCaseMode() {
  FlushProjectSearchEditField();
  switch (context_.current_project_state.overlay.workflow.project_search.options.case_mode) {
    case project::ProjectSearchCaseMode::Smart:
      context_.current_project_state.overlay.workflow.project_search.options.case_mode =
          project::ProjectSearchCaseMode::Sensitive;
      break;
    case project::ProjectSearchCaseMode::Sensitive:
      context_.current_project_state.overlay.workflow.project_search.options.case_mode =
          project::ProjectSearchCaseMode::Insensitive;
      break;
    case project::ProjectSearchCaseMode::Insensitive:
      context_.current_project_state.overlay.workflow.project_search.options.case_mode = project::ProjectSearchCaseMode::Smart;
      break;
  }
  RefreshProjectSearch();
  RequestPreparedFrame();
}

void WorkspaceShell::ToggleProjectSearchHiddenFiles() {
  FlushProjectSearchEditField();
  context_.current_project_state.overlay.workflow.project_search.options.show_hidden =
      !context_.current_project_state.overlay.workflow.project_search.options.show_hidden;
  RefreshProjectSearch();
  RequestPreparedFrame();
}

void WorkspaceShell::RequestProjectSearchReplaceAll() {
  ProjectSearchState& ps = context_.current_project_state.overlay.workflow.project_search;
  if (ps.editing) {
    CommitProjectSearchEdit();
  }
  if (ps.query.text().empty() || !ProjectSearchCanReplaceAll() ||
      context_.current_project_state.root.empty()) {
    return;
  }
  const std::string& replacement = ps.replace_text.text();
  const std::string with =
      replacement.empty() ? std::string(" with nothing (deleting them)")
                          : " with \"" + replacement + "\"";
  std::string detail;
  const bool complete = !ps.running && !ps.truncated && ps.searched_query == ps.query.text() &&
                        ps.results.size() < kMaxProjectSearchResults;
  if (complete) {
    std::size_t files = 0;
    for (std::size_t i = 0; i < ps.results.size(); ++i) {
      if (i == 0 || ps.results[i].relative_path != ps.results[i - 1].relative_path) {
        ++files;
      }
    }
    if (ps.results.empty()) {
      return;
    }
    detail = "Replace " + std::to_string(ps.results.size()) +
             (ps.results.size() == 1 ? " occurrence" : " occurrences") + " across " +
             std::to_string(files) + (files == 1 ? " file" : " files") + with + "?";
  } else {
    detail = "Replace every match of \"" + ps.query.text() + "\" in the project" + with + "?";
  }
  OpenPromptSurface(PromptSurfaceState::Action::ConfirmProjectReplaceAll,
                    PromptSurfaceState::Kind::Confirm, context_.current_project_state.root);
  context_.prompts.surface.detail = std::move(detail);
}

void WorkspaceShell::ReplaceAllProjectSearchMatches() {
  ProjectSearchState& ps = context_.current_project_state.overlay.workflow.project_search;
  if (ps.query.text().empty() || !ProjectSearchCanReplaceAll()) {
    return;
  }
  ps.error.clear();

  const std::filesystem::path root = context_.current_project_state.root;
  if (root.empty()) {
    return;
  }

  const bool results_cover_all_matches =
      !ps.running && !ps.truncated && ps.results.size() < kMaxProjectSearchResults &&
      ps.searched_query == ps.query.text();
  std::vector<std::filesystem::path> files = ProjectReplaceCandidateFiles(
      ps, context_.current_project_state.file_index, results_cover_all_matches);
  if (files.empty()) {
    return;
  }

  const std::string query = ps.query.text();
  const std::string replace_text = ps.replace_text.text();
  const bool case_sensitive = ProjectSearchReplaceCaseSensitive();

  std::shared_ptr<util::CompiledRegex> regex;
  if (ps.options.pattern_mode == project::ProjectSearchPatternMode::Regex) {
    const uint32_t regex_options = util::SearchRegexCompileOptions(query, case_sensitive);
    regex = std::make_shared<util::CompiledRegex>(query, regex_options,
                                                  "Invalid project search pattern",
                                                  util::AsciiTwin::Build);
    if (!regex->valid()) {
      ps.error = regex->error();
      RequestPreparedFrame();
      return;
    }
  }

  DirtyBufferReplacement buffers = ReplaceInDirtyBuffers(
      context_.current_project_state.editor_groups, root, files,
      ReplaceSpec{.query = query,
                  .replace_text = replace_text,
                  .case_sensitive = case_sensitive,
                  .regex = regex.get()});
  if (buffers.invalid_replacement) {
    ps.error = "Replace-all aborted: invalid replacement pattern.";
    RequestPreparedFrame();
    return;
  }
  if (!buffers.edits.empty()) {
    (void)workspace_edit_service_.ApplyBufferEdits(buffers.edits);
    RestoreKeptCarets(buffers.carets);
    const std::size_t edited = buffers.edits.size();
    RequestPreparedFrame();
    Notify(NotificationService::Tone::Info,
           "Replaced " + std::to_string(buffers.replacements) + " in " + std::to_string(edited) +
               (edited == 1 ? " unsaved editor" : " unsaved editors") + " (not yet saved)");
  }
  std::erase_if(files, [&](const std::filesystem::path& relative_path) {
    return buffers.handled.count((root / relative_path).lexically_normal().string()) != 0;
  });
  if (files.empty()) {
    return;
  }
  std::unordered_set<std::string> dirty_open = std::move(buffers.dirty_elsewhere);

  const std::size_t aggregate_cap = replace_all_aggregate_cap_bytes_;
  const std::uint64_t generation = ++project_replace_generation_;
  project::FileWriteGate* gate = &context_.current_project_state.write_gate();

  project_background_executor_.PostLatest(
      "project-replace-all",
      [this, files = std::move(files), dirty_open = std::move(dirty_open), query, replace_text,
       case_sensitive, regex, root, aggregate_cap, generation, gate]() mutable {
        ProjectReplaceOutcome outcome =
            RunProjectReplace(root, files, dirty_open, query, replace_text, case_sensitive,
                              regex.get(), aggregate_cap, *gate);
        outcome.project_root = root;
        outcome.generation = generation;
        project_replace_mailbox_.Post([this, outcome = std::move(outcome)]() mutable {
          ApplyProjectReplaceOutcome(std::move(outcome));
        });
      });
}

void WorkspaceShell::ApplyProjectReplaceOutcome(ProjectReplaceOutcome outcome) {
  if (outcome.generation != project_replace_generation_ ||
      outcome.project_root != context_.current_project_state.root) {
    return;
  }

  ProjectSearchState& ps = context_.current_project_state.overlay.workflow.project_search;
  switch (outcome.status) {
    case ProjectReplaceOutcome::Status::NothingToDo:
      return;
    case ProjectReplaceOutcome::Status::BlockedByDirty:
      ps.error =
          "Replace-all aborted: save open changes to " + outcome.blocked_relative_path + " first.";
      RequestPreparedFrame();
      return;
    case ProjectReplaceOutcome::Status::CapExceeded:
      ps.error = "Replace-all aborted: too much content to modify at once.";
      RequestPreparedFrame();
      return;
    case ProjectReplaceOutcome::Status::InvalidReplacement:
      ps.error = "Replace-all aborted: invalid replacement pattern.";
      RequestPreparedFrame();
      return;
    case ProjectReplaceOutcome::Status::Applied:
      break;
  }

  bool reloaded_open_view = false;
  for (const auto& change : outcome.written) {
    std::optional<editor::TextViewport> reopened_view;
    for (std::size_t group_index = 0;
         group_index < context_.current_project_state.editor_groups.size(); ++group_index) {
      EditorGroup& group = context_.current_project_state.editor_groups[group_index];
      const bool is_focused_group =
          group_index == context_.current_project_state.focused_group_index;
      for (std::size_t i = 0; i < group.open_tabs.size(); ++i) {
        auto& tab = group.open_tabs[i];
        const bool compare_side_of_file =
            tab.kind == TabEntry::Kind::Compare && tab.compare.has_value() &&
            CompareRightSideIsALiveBuffer(*tab.compare) &&
            util::SameAsNormalizedPath(tab.compare->right_viewport.path(), change.absolute_path);
        if (!compare_side_of_file &&
            (tab.kind != TabEntry::Kind::Editor || !tab.editor_state.has_value())) {
          continue;
        }
        if (!compare_side_of_file && EditorViewPath(*tab.editor_state) != change.absolute_path) {
          continue;
        }
        const editor::TextViewport& current_view =
            compare_side_of_file ? tab.compare->right_viewport : tab.editor_state->viewport;
        if (current_view.dirty()) {
          continue;
        }

        if (!reopened_view.has_value()) {
          editor::TextViewport fresh_view;
          if (!fresh_view.OpenFile(change.absolute_path)) {
            continue;
          }
          ApplyEditorPreferences(fresh_view);
          ApplyDetectedIndentOnOpen(fresh_view);
          reopened_view = std::move(fresh_view);
        }
        if (compare_side_of_file) {
          RepointCompareRightSideToReloadedBuffer(*tab.compare, *reopened_view);
          reloaded_open_view = true;
          continue;
        }
        auto& editor_state = *tab.editor_state;
        editor_state.viewport = *reopened_view;
        reloaded_open_view = true;
        editor_state.restore.path = change.absolute_path;
        editor_state.restore.cursor_line = reopened_view->cursor_line();
        editor_state.restore.cursor_column = reopened_view->cursor_column();
        editor_state.restore.scroll_line = reopened_view->scroll_line();
        editor_state.restore.horizontal_scroll = reopened_view->horizontal_scroll();
        editor_state.content = EditorTabState::Content::Ready;
        if (is_focused_group && i == group.active_tab_index) {
          SyncActiveEditorTabMetadata();
        }
      }
    }
  }

  platform::IndexUpdateBatch metadata_updates;
  metadata_updates.is_initial = false;
  metadata_updates.changes.reserve(outcome.written.size());
  for (const auto& change : outcome.written) {
    const std::optional<platform::FileMetadata> metadata =
        platform::ReadFileMetadata(change.absolute_path);
    if (!metadata || metadata->type != platform::PathType::RegularFile) {
      continue;
    }
    metadata_updates.changes.push_back(platform::IndexUpdateBatch::Change{
        .kind = platform::IndexUpdateBatch::Kind::CreatedOrModified,
        .entry = platform::IndexFileEntry{
            .relative_path = change.relative_path,
            .mtime = metadata->mtime,
            .size = metadata->size,
        },
    });
  }
  if (!metadata_updates.changes.empty()) {
    (void)context_.current_project_state.file_index.ApplyBatch(metadata_updates);
  }
  if (reloaded_open_view) {
    RequestPreparedFrame();
  }
  RefreshProjectFileViews();
  RequestAutomaticGitSidebarRefresh();
  if (outcome.failed_write_count > 0) {
    const std::size_t attempted = outcome.written.size() + outcome.failed_write_count;
    ps.error = "Replace-all wrote " + std::to_string(outcome.written.size()) + " of " +
               std::to_string(attempted) + " files; " + std::to_string(outcome.failed_write_count) +
               " could not be written (" + outcome.first_write_failure +
               (outcome.failed_write_count > 1 ? ", and others" : "") + ").";
    RequestPreparedFrame();
  }
}

const std::vector<int>& WorkspaceShell::BuildProjectSearchLineMap() const {
  const auto& search = context_.current_project_state.overlay.workflow.project_search;
  if (!search.cached_line_map_valid ||
      search.cached_line_map_revision != search.results_revision) {
    search.cached_line_map = BuildProjectSearchResultLineMap(search.results);
    search.cached_line_map_revision = search.results_revision;
    search.cached_line_map_valid = true;
  }
  return search.cached_line_map;
}

int WorkspaceShell::ProjectSearchLineForResult(std::size_t index) const {
  return FindProjectSearchResultLine(BuildProjectSearchLineMap(), index);
}

void WorkspaceShell::MoveProjectSearchSelection(int delta) {
  if (context_.current_project_state.overlay.workflow.project_search.results.empty() || delta == 0) {
    return;
  }

  const int current = static_cast<int>(context_.current_project_state.overlay.workflow.project_search.selected_index);
  const int max_index = static_cast<int>(context_.current_project_state.overlay.workflow.project_search.results.size()) - 1;
  context_.current_project_state.overlay.workflow.project_search.selected_index =
      static_cast<std::size_t>(std::clamp(current + delta, 0, max_index));
  if (const auto layout = CurrentWorkspaceLayout(); layout.has_value()) {
    if (ActiveSidebarMode() == SidebarMode::Search && layout->sidebar.h > 0.0f) {
      const auto line_map = BuildProjectSearchLineMap();
      const auto list_layout =
          ComputeProjectSearchSidebarListLayout(layout->sidebar, line_map.size());
      const int selected_line = ProjectSearchLineForResult(
          context_.current_project_state.overlay.workflow.project_search.selected_index);
      context_.current_project_state.sidebar.scroll_row =
          RevealScrollableListIndex(list_layout, selected_line);
    }
    if (context_.current_project_state.overlay.visible) {
      RevealOverlaySelection(ComputeOverlayRect(layout->overlay_anchor));
    }
  }
  RequestPreparedFrame();
}

}
