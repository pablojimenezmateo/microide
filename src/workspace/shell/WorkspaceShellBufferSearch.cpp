#include "workspace/shell/WorkspaceShell.h"

#include "util/PerformanceCounters.h"
#include "util/PerformanceTrace.h"

#include <limits>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "util/PathMatch.h"
#include "workspace/BufferFindScope.h"
#include "workspace/WorkspaceTextSearch.h"

namespace microide::workspace {

namespace {

util::CompiledRegex CompileBufferSearchRegex(const std::string& query, bool case_sensitive) {
  const std::uint32_t options =
      util::SearchRegexCompileOptions(query, case_sensitive) | PCRE2_MULTILINE;
  return util::CompiledRegex(query, options, {}, util::AsciiTwin::Build);
}

BufferSearchOptions OptionsOf(const BufferSearchState& state) {
  return BufferSearchOptions{
      .case_sensitive = state.match_case,
      .whole_word = state.whole_word,
      .scope = state.scope.has_value() ? std::optional(state.scope->range) : std::nullopt,
  };
}

editor::SelectionRange WholeDocumentRange(const editor::TextViewport& viewport) {
  const std::size_t line_count = viewport.lines().LineCount();
  const std::size_t last = line_count == 0 ? 0 : line_count - 1;
  return editor::SelectionRange{
      .start = editor::TextPosition{0, 0},
      .end = editor::TextPosition{last, line_count == 0 ? 0 : viewport.lines().LineLength(last)},
  };
}

std::string BuildWholeBufferContent(const editor::TextViewport& viewport) {
  std::string content;
  viewport.lines().AppendWholeText(content);
  return content;
}

class AscendingBufferOffsets {
 public:
  explicit AscendingBufferOffsets(const editor::TextBuffer& lines) : lines_(lines) {}

  std::size_t Of(const editor::TextPosition& position) {
    for (; line_ < position.line; ++line_) {
      line_start_ += lines_.LineLength(line_) + 1;
    }
    return line_start_ + position.column;
  }

 private:
  const editor::TextBuffer& lines_;
  std::size_t line_ = 0;
  std::size_t line_start_ = 0;
};

class AscendingBufferPositions {
 public:
  explicit AscendingBufferPositions(const editor::TextBuffer& lines) : lines_(lines) {}

  editor::TextPosition At(std::size_t offset) {
    while (line_ + 1 < lines_.LineCount() && offset > line_start_ + lines_.LineLength(line_)) {
      line_start_ += lines_.LineLength(line_) + 1;
      ++line_;
    }
    return {line_, offset - line_start_};
  }

 private:
  const editor::TextBuffer& lines_;
  std::size_t line_ = 0;
  std::size_t line_start_ = 0;
};

void ReplaceAllRegexMatches(editor::TextViewport& viewport,
                            const std::string& query,
                            std::string_view replacement,
                            const BufferSearchOptions& options) {
  const util::CompiledRegex pattern = CompileBufferSearchRegex(query, options.case_sensitive);
  if (!pattern.valid()) {
    return;
  }
  const editor::SelectionRange range = options.scope.value_or(WholeDocumentRange(viewport));
  const std::string content = BuildWholeBufferContent(viewport);
  AscendingBufferOffsets offsets(viewport.lines());
  const std::size_t begin = offsets.Of(range.start);
  const std::size_t end = offsets.Of(range.end);
  struct Replaced {
    std::size_t match_start = 0;
    std::size_t match_end = 0;
    std::size_t text_start = 0;
  };
  std::vector<Replaced> replaced;
  using Verdict = util::CompiledRegex::SubstituteVerdict;
  std::string rebuilt;
  const int result = pattern.SubstituteInto(
      content, replacement, rebuilt, begin, [&](std::size_t match_start, std::size_t match_end) {
        if (match_end > end) {
          return Verdict::Stop;
        }
        if (options.whole_word && !util::SearchMatchStandsAlone(content, match_start, match_end)) {
          return Verdict::Keep;
        }
        const std::size_t copied_to = replaced.empty() ? 0 : replaced.back().match_end;
        replaced.push_back({match_start, match_end, rebuilt.size() + (match_start - copied_to)});
        return Verdict::Replace;
      });
  if (result < 0) {
    return;
  }
  std::vector<editor::RangeReplacement> edits;
  edits.reserve(replaced.size());
  AscendingBufferPositions positions(viewport.lines());
  for (std::size_t i = 0; i < replaced.size(); ++i) {
    const auto& [match_start, match_end, text_start] = replaced[i];
    const bool last = i + 1 == replaced.size();
    const std::size_t kept_after = (last ? content.size() : replaced[i + 1].match_start) - match_end;
    const std::size_t text_end = (last ? rebuilt.size() : replaced[i + 1].text_start) - kept_after;
    const editor::TextPosition start = positions.At(match_start);
    edits.push_back({.range = {start, positions.At(match_end)},
                     .text = std::string_view(rebuilt).substr(text_start, text_end - text_start)});
  }
  (void)viewport.ReplaceEach(edits);
}

}

void WorkspaceShell::ToggleBufferSearchOption(BufferFindToggle toggle) {
  auto& buffer_search = context_.current_project_state.overlay.workflow.buffer_search;
  switch (toggle) {
    case BufferFindToggle::MatchCase:
      buffer_search.match_case = !buffer_search.match_case;
      break;
    case BufferFindToggle::WholeWord:
      buffer_search.whole_word = !buffer_search.whole_word;
      break;
    case BufferFindToggle::Regex:
      buffer_search.regex = !buffer_search.regex;
      break;
    case BufferFindToggle::InSelection:
      if (buffer_search.scope.has_value()) {
        buffer_search.scope.reset();
      } else if (const editor::TextViewport* viewport = ActiveEditorViewport(); viewport != nullptr) {
        FollowFindScopes(buffer_search, *viewport);
        const auto selection = viewport->selection_range();
        const bool widget_selection =
            selection.has_value() && BufferSearchMatchesAreFresh() &&
            buffer_search.selected_index < buffer_search.matches.size() &&
            editor::TextViewport::NormalizeRange(*selection) == buffer_search.matches[buffer_search.selected_index];
        if (widget_selection && buffer_search.opened_over.has_value()) {
          buffer_search.scope = buffer_search.opened_over;
        } else {
          buffer_search.scope = FindScopeAt(*viewport);
        }
      }
      break;
    case BufferFindToggle::Count:
      return;
  }
  RefreshBufferSearch();
}

void WorkspaceShell::RefreshBufferSearch() { RefreshBufferSearch(true); }

bool WorkspaceShell::BufferSearchMatchesAreFresh() const {
  const auto& buffer_search = context_.current_project_state.overlay.workflow.buffer_search;
  const editor::TextViewport* viewport = ActiveEditorViewport();
  return buffer_search.matches_viewport == static_cast<const void*>(viewport) &&
         (viewport == nullptr ||
          (buffer_search.matches_document == viewport->document_identity() &&
           buffer_search.matches_content_revision == viewport->content_revision()));
}

void WorkspaceShell::RefreshBufferSearchIfStale() {
  const OverlayMode mode = context_.current_project_state.overlay.mode;
  if (mode != OverlayMode::BufferSearch && mode != OverlayMode::BufferReplace) {
    return;
  }
  auto& buffer_search = context_.current_project_state.overlay.workflow.buffer_search;
  if (const editor::TextViewport* viewport = ActiveEditorViewport(); viewport != nullptr) {
    FollowFindScopes(buffer_search, *viewport);
  }
  if (buffer_search.query.text().empty() || BufferSearchMatchesAreFresh()) {
    return;
  }
  util::PerformanceTrace::Scope scope("WorkspaceShell::RefreshBufferSearchIfStale");
  util::AddPerformanceCounter(util::PerfCounterId::SearchBufferRefreshesAfterEdit);
  RefreshBufferSearch(false);
}

void WorkspaceShell::RefreshBufferSearch(bool reveal) {
  util::PerformanceTrace::Scope scope("WorkspaceShell::RefreshBufferSearch");
  util::AddPerformanceCounter(util::PerfCounterId::SearchBufferRefreshes);
  editor::TextViewport* viewport = ActiveEditorViewport();
  auto& buffer_search = context_.current_project_state.overlay.workflow.buffer_search;
  if (viewport == nullptr) {
    buffer_search.matches.clear();
    ++buffer_search.matches_revision;
    buffer_search.matches_viewport = nullptr;
    buffer_search.matches_document = nullptr;
    buffer_search.matches_content_revision = 0;
    buffer_search.selected_index = 0;
    buffer_search.incremental = {};
    return;
  }

  const std::string& query = buffer_search.query.text();
  const editor::TextBuffer& buffer = viewport->lines();
  const std::uint64_t content_revision = viewport->content_revision();
  FollowFindScopes(buffer_search, *viewport);
  const std::optional<editor::SelectionRange> find_scope =
      buffer_search.scope.has_value() ? std::optional(buffer_search.scope->range) : std::nullopt;

  auto& incremental = buffer_search.incremental;
  std::size_t lines_scanned = buffer.LineCount();
  if (buffer_search.regex) {
    const util::CompiledRegex pattern = CompileBufferSearchRegex(query, buffer_search.match_case);
    buffer_search.matches = pattern.valid()
                                ? FindRegexSearchMatches(buffer, pattern, OptionsOf(buffer_search))
                                : std::vector<editor::SelectionRange>{};
    incremental.valid = false;
  } else {
    const bool options_unchanged = incremental.match_case == buffer_search.match_case &&
                                   incremental.whole_word == buffer_search.whole_word &&
                                   incremental.scope == find_scope;
    const bool query_extends =
        buffer_search.match_case
            ? query.size() >= incremental.query.size() && query.starts_with(incremental.query)
            : QueryExtendsCaseInsensitive(incremental.query, query);
    const bool can_refine = incremental.valid && options_unchanged &&
                            incremental.viewport == static_cast<const void*>(viewport) &&
                            incremental.document == viewport->document_identity() &&
                            incremental.content_revision == content_revision &&
                            !incremental.query.empty() && query_extends &&
                            buffer_search.matches.size() < kMaxBufferSearchMatches;
    const bool same_search_before_an_edit =
        incremental.valid && options_unchanged && !find_scope.has_value() &&
        incremental.viewport == static_cast<const void*>(viewport) &&
        incremental.document == viewport->document_identity() && incremental.query == query &&
        buffer_search.matches.size() < kMaxBufferSearchMatches;
    const editor::AppliedEdit* edit =
        same_search_before_an_edit ? viewport->AppliedEditFromRevision(incremental.content_revision) : nullptr;
    if (edit != nullptr) {
      FollowedSearchMatches followed = FollowLiteralSearchMatchesThroughEdit(
          buffer, query, std::move(buffer_search.matches), *edit, OptionsOf(buffer_search));
      buffer_search.matches = std::move(followed.matches);
      lines_scanned = followed.lines_scanned;
    } else {
      buffer_search.matches =
          can_refine ? RefineLiteralSearchMatches(buffer, query, buffer_search.matches,
                                                  OptionsOf(buffer_search))
                     : FindLiteralSearchMatches(buffer, query, OptionsOf(buffer_search));
    }
    incremental.valid = true;
    incremental.viewport = viewport;
    incremental.document = viewport->document_identity();
    incremental.content_revision = content_revision;
    incremental.query = query;
    incremental.match_case = buffer_search.match_case;
    incremental.whole_word = buffer_search.whole_word;
    incremental.scope = find_scope;
  }
  ++buffer_search.matches_revision;
  buffer_search.matches_viewport = viewport;
  buffer_search.matches_document = viewport->document_identity();
  buffer_search.matches_content_revision = content_revision;
  util::AddPerformanceCounter(util::PerfCounterId::SearchBufferRefreshLinesScanned, lines_scanned);

  buffer_search.selected_index = 0;
  if (!buffer_search.matches.empty()) {
    const editor::TextPosition seed =
        viewport->selection_range().has_value()
            ? viewport->selection_range()->start
            : editor::TextPosition{viewport->cursor_line(), viewport->cursor_column()};
    const auto at_or_after = std::lower_bound(
        buffer_search.matches.begin(), buffer_search.matches.end(), seed,
        [](const editor::SelectionRange& match, const editor::TextPosition& position) {
          return match.start.line < position.line ||
                 (match.start.line == position.line && match.start.column < position.column);
        });
    if (at_or_after != buffer_search.matches.end()) {
      buffer_search.selected_index =
          static_cast<std::size_t>(at_or_after - buffer_search.matches.begin());
    }
    if (reveal) {
      RevealBufferSearchMatch(buffer_search.matches[buffer_search.selected_index]);
    }
  }
  ResetOverlayScroll();
  RequestPreparedFrame();
}

void WorkspaceShell::OpenBufferSearchFromProjectSearchResult() {
  auto& project_search = context_.current_project_state.overlay.workflow.project_search;
  if (project_search.results.empty() ||
      project_search.selected_index >= project_search.results.size()) {
    return;
  }
  std::string query = project_search.query.text();
  if (query.empty()) {
    return;
  }
  const auto& result = project_search.results[project_search.selected_index];
  const std::size_t target_line = result.line;
  const std::size_t target_column = result.column;

  ShowOverlay(OverlayMode::BufferSearch);
  context_.current_project_state.overlay.buffer_search_field = BufferSearchField::Search;
  ResetBufferSearchFoldRevealState(false);

  auto& buffer_search = context_.current_project_state.overlay.workflow.buffer_search;
  buffer_search.query.SetText(std::move(query));
  buffer_search.replace_text.SetText("");
  RefreshBufferSearch();

  if (buffer_search.matches.empty()) {
    return;
  }

  std::size_t selected = buffer_search.matches.size() - 1;
  for (std::size_t i = 0; i < buffer_search.matches.size(); ++i) {
    const auto& start = buffer_search.matches[i].start;
    if (start.line > target_line ||
        (start.line == target_line && start.column >= target_column)) {
      selected = i;
      break;
    }
  }
  buffer_search.selected_index = selected;
  RevealBufferSearchMatch(buffer_search.matches[selected]);
  if (const auto layout = CurrentWorkspaceLayout(); layout.has_value()) {
    RevealOverlaySelection(ComputeOverlayRect(layout->overlay_anchor));
  }
  RequestPreparedFrame();
}

void WorkspaceShell::MoveBufferSearchSelection(int delta) {
  auto& buffer_search = context_.current_project_state.overlay.workflow.buffer_search;
  if (!BufferSearchMatchesAreFresh() && !buffer_search.query.text().empty()) {
    RefreshBufferSearch(false);
    if (delta > 0) {
      --delta;
    }
    if (delta == 0 && !buffer_search.matches.empty()) {
      RevealBufferSearchMatch(buffer_search.matches[buffer_search.selected_index]);
      RequestPreparedFrame();
      return;
    }
  }
  if (buffer_search.matches.empty() || delta == 0) {
    return;
  }

  const int count = static_cast<int>(buffer_search.matches.size());
  const int current = static_cast<int>(buffer_search.selected_index);
  buffer_search.selected_index =
      static_cast<std::size_t>(((current + delta) % count + count) % count);
  RevealBufferSearchMatch(buffer_search.matches[buffer_search.selected_index]);
  if (context_.current_project_state.overlay.visible) {
    if (const auto layout = CurrentWorkspaceLayout(); layout.has_value()) {
      RevealOverlaySelection(ComputeOverlayRect(layout->overlay_anchor));
    }
  }
  RequestPreparedFrame();
}

void WorkspaceShell::ReplaceCurrentBufferSearchMatch() {
  if (!BufferSearchMatchesAreFresh()) {
    RefreshBufferSearch(false);
  }
  auto& buffer_search = context_.current_project_state.overlay.workflow.buffer_search;
  if (buffer_search.matches.empty() ||
      buffer_search.selected_index >= buffer_search.matches.size()) {
    return;
  }

  editor::TextViewport* viewport = ActiveEditorViewport();
  if (viewport == nullptr || viewport != ActiveEditableViewport()) {
    return;
  }
  buffer_search.preserve_temporarily_expanded_folds = true;
  const auto match = buffer_search.matches[buffer_search.selected_index];

  bool replaced = false;
  if (buffer_search.regex) {
    const std::string& query = buffer_search.query.text();
    const util::CompiledRegex pattern = CompileBufferSearchRegex(query, buffer_search.match_case);
    if (!pattern.valid() || match.start.line >= viewport->lines().LineCount()) {
      return;
    }
    const std::string content = BuildWholeBufferContent(*viewport);
    const std::optional<std::string> expanded = pattern.ExpandMatchAt(
        content, AscendingBufferOffsets(viewport->lines()).Of(match.start), buffer_search.replace_text.text());
    if (!expanded.has_value()) {
      return;
    }
    replaced = viewport->ReplaceRange(match, *expanded);
  } else {
    replaced = viewport->ReplaceRange(match, buffer_search.replace_text.text());
  }
  if (!replaced) {
    if (viewport->read_only()) {
      return;
    }
    MoveBufferSearchSelection(1);
    return;
  }

  RefreshBufferSearch();
  if (!buffer_search.matches.empty()) {
    buffer_search.selected_index =
        std::min(buffer_search.selected_index, buffer_search.matches.size() - 1);
    RevealBufferSearchMatch(buffer_search.matches[buffer_search.selected_index]);
  }
  RequestPreparedFrame();
}

void WorkspaceShell::ReplaceAllBufferSearchMatches() {
  if (!BufferSearchMatchesAreFresh()) {
    RefreshBufferSearch(false);
  }
  auto& buffer_search = context_.current_project_state.overlay.workflow.buffer_search;
  if (buffer_search.query.text().empty()) {
    return;
  }

  editor::TextViewport* viewport = ActiveEditorViewport();
  if (viewport == nullptr || viewport != ActiveEditableViewport()) {
    return;
  }
  buffer_search.preserve_temporarily_expanded_folds = true;
  const std::string& query = buffer_search.query.text();
  const std::string& replacement = buffer_search.replace_text.text();
  BufferSearchOptions options = OptionsOf(buffer_search);
  options.max_matches = std::numeric_limits<std::size_t>::max();
  if (buffer_search.regex) {
    ReplaceAllRegexMatches(*viewport, query, replacement, options);
  } else {
    const std::vector<editor::SelectionRange> matches = FindLiteralSearchMatches(viewport->lines(), query, options);
    (void)viewport->ReplaceAllRanges(matches, replacement);
  }
  RefreshBufferSearch();
}

void WorkspaceShell::RevealBufferSearchMatch(const editor::SelectionRange& match) {
  editor::TextViewport* viewport = ActiveEditorViewport();
  if (viewport == nullptr) {
    return;
  }
  viewport->JumpCursorTo(match.start.line, match.start.column);
  viewport->JumpCursorTo(match.end.line, match.end.column, true);

  auto& buffer_search = context_.current_project_state.overlay.workflow.buffer_search;
  editor::FoldingModel* model = EnsureActiveFoldingModelFresh();
  if (model == nullptr) {
    return;
  }

  bool changed = false;
  std::vector<editor::FoldRange> hiding;
  for (const editor::FoldRange& range : model->collapsed_ranges()) {
    if (match.start.line > range.opener_line && match.start.line <= range.closer_line) {
      hiding.push_back(range);
    }
  }
  for (const editor::FoldRange& range : hiding) {
    if (model->Expand(range.opener_line)) {
      if (buffer_search.temporarily_expanded_folds.empty()) {
        buffer_search.temporarily_expanded_fold_tab_path = viewport->path().lexically_normal();
      }
      const auto already = std::find_if(buffer_search.temporarily_expanded_folds.begin(),
                                        buffer_search.temporarily_expanded_folds.end(),
                                        [&](const editor::FoldRange& entry) {
                                          return entry.opener_line == range.opener_line;
                                        });
      if (already == buffer_search.temporarily_expanded_folds.end()) {
        buffer_search.temporarily_expanded_folds.push_back(range);
      }
      changed = true;
    }
  }

  if (changed) {
    RequestPreparedFrame();
  }
}

void WorkspaceShell::ResetBufferSearchFoldRevealState(bool preserve_expanded_folds) {
  auto& buffer_search = context_.current_project_state.overlay.workflow.buffer_search;
  const bool should_restore =
      !preserve_expanded_folds && !buffer_search.preserve_temporarily_expanded_folds &&
      !buffer_search.temporarily_expanded_folds.empty();
  if (should_restore) {
    editor::TextViewport* viewport = ActiveEditorViewport();
    editor::FoldingModel* model = EnsureActiveFoldingModelFresh();
    if (viewport != nullptr && model != nullptr &&
        util::SameAsNormalizedPath(viewport->path(),
                                   buffer_search.temporarily_expanded_fold_tab_path)) {
      bool changed = false;
      for (auto it = buffer_search.temporarily_expanded_folds.rbegin();
           it != buffer_search.temporarily_expanded_folds.rend(); ++it) {
        changed = model->CollapseRange(*it) || changed;
      }
      if (changed) {
        RequestPreparedFrame();
      }
    }
  }

  buffer_search.temporarily_expanded_folds.clear();
  buffer_search.temporarily_expanded_fold_tab_path.clear();
  buffer_search.preserve_temporarily_expanded_folds = false;
}

std::optional<editor::SelectionRange> WorkspaceShell::ActiveBufferSearchMatch() const {
  if (!context_.current_project_state.overlay.visible ||
      (context_.current_project_state.overlay.mode != OverlayMode::BufferSearch &&
       context_.current_project_state.overlay.mode != OverlayMode::BufferReplace) ||
      context_.current_project_state.overlay.workflow.buffer_search.matches.empty() ||
      context_.current_project_state.overlay.workflow.buffer_search.selected_index >=
          context_.current_project_state.overlay.workflow.buffer_search.matches.size()) {
    return std::nullopt;
  }
  return context_.current_project_state.overlay.workflow.buffer_search.matches[context_.current_project_state.overlay.workflow.buffer_search.selected_index];
}

}
