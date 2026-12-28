#include "workspace/shell/WorkspaceShell.h"

#include "workspace/render/CodeLensLayout.h"
#include "workspace/render/EditorTextRow.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <string_view>

#include "editor/DiagnosticsRender.h"
#include "editor/DiagnosticsStore.h"
#include "editor/EolDecorationLayout.h"
#include "editor/TextLayout.h"
#include "util/DebugTrace.h"
#include "util/PerformanceTrace.h"
#include "workspace/coordinators/EditorPointerHit.h"
#include "workspace/git/CompareTabReview.h"
#include "workspace/render/RenderViewModelBuilder.h"
#include "workspace/WorkspaceLayout.h"

namespace microide::workspace {

namespace {

constexpr std::size_t kMaxHoverResolveLineBytes = 1u << 20;

constexpr Uint64 kNoHoverRetryMs = 1000;

void LogHoverGate(const char* reason) {
  static const char* last = nullptr;
  if (!util::DebugTrace::Enabled() || reason == last) {
    return;
  }
  last = reason;
  util::DebugTrace::Note("hover-gate", reason);
}

void LogHoverGate(const char* reason, std::string_view expr) {
  static const char* last_reason = nullptr;
  if (!util::DebugTrace::Enabled() || reason == last_reason) {
    return;
  }
  last_reason = reason;
  util::DebugTrace::Note("hover-gate", reason, expr);
}


std::optional<std::size_t> HoveredTextColumn(const HoverRow& hover, float x) {
  if (hover.text.empty() || hover.text.size() > kMaxHoverResolveLineBytes) {
    return std::nullopt;
  }
  const std::optional<std::size_t> column = hover.row.ColumnAtX(x);
  if (!column.has_value()) {
    return std::nullopt;
  }
  const std::size_t text_column =
      editor::TextLayout::TextColumnForVisualColumn(hover.text, *column, hover.viewport->tab_size());
  return text_column < hover.text.size() ? std::optional<std::size_t>(text_column) : std::nullopt;
}

HoveredText DescribedText(const HoverRow& hover) {
  return {.viewport = hover.viewport, .content_revision = hover.viewport->content_revision(), .line = hover.row.line};
}

SDL_FRect RectOfText(const HoverRow& hover, std::size_t start, std::size_t end) {
  const std::size_t tab_size = hover.viewport->tab_size();
  return hover.row.RectOfColumns(editor::TextLayout::VisualColumnForTextColumn(hover.text, start, tab_size),
                                 editor::TextLayout::VisualColumnForTextColumn(hover.text, end, tab_size));
}

}

std::optional<EditorHoverTarget> WorkspaceShell::DiagnosticHoverTarget(const HoverRow& hover, float x, float y) const {
  if (hover.surface != TabEntry::Kind::Editor && hover.viewport->dirty()) {
    return std::nullopt;
  }
  const auto* published =
      RenderViewModelBuilder(context_).BuildHoverTargets().diagnostics_store->FindByPathKey(hover.viewport->path_key());
  if (published == nullptr || published->empty()) {
    return std::nullopt;
  }
  static thread_local std::vector<editor::PublishedDiagnostic> filtered;
  const EditorTextRow& row = hover.row;
  for (const editor::PublishedDiagnostic& diagnostic : editor::FilterDiagnosticsAtLeastSeverity(
           std::span<const editor::PublishedDiagnostic>(*published),
           editor::ParseDiagnosticSeverity(GetSettingValue("diagnostics.min_severity").value_or("hint")), filtered)) {
    const auto underline = editor::DiagnosticUnderlineRect(
        editor_text_renderer_, row.text_x, row.top, row.line_height, hover.text, row.line, row.first_column,
        row.visible_columns, hover.viewport->tab_size(), diagnostic);
    if (!underline.has_value()) {
      continue;
    }
    const std::size_t start =
        row.first_column + static_cast<std::size_t>(std::lround((underline->x - row.text_x) / row.char_width));
    const SDL_FRect anchor =
        row.RectOfColumns(start, start + static_cast<std::size_t>(std::lround(underline->w / row.char_width)));
    if (Contains(anchor, x, y)) {
      return EditorHoverTarget{
          .kind = EditorHoverTarget::Kind::Diagnostic,
          .anchor_rect = anchor,
          .blame_line_index = 0,
          .diagnostic = diagnostic,
          .plugin_hover = std::nullopt,
      };
    }
  }
  return std::nullopt;
}

std::optional<EditorHoverTarget> WorkspaceShell::PluginHoverTarget(const HoverRow& hover, float x) const {
  util::PerformanceTrace::Scope perf_scope("WorkspaceShell::PluginHoverTarget");
  const std::optional<std::size_t> text_column = HoveredTextColumn(hover, x);
  if (!text_column.has_value()) {
    return std::nullopt;
  }

  const std::filesystem::path& path = hover.viewport->path();
  const std::size_t query_line = hover.row.line + 1;
  const std::size_t query_column = *text_column + 1;
  HoverAnswer answer;
  const bool retry_no_answer = plugin_hover_cache_.state == PluginHoverCache::State::Failed &&
                               !plugin_hover_cache_.server_ended &&
                               SDL_GetTicks() - plugin_hover_cache_.failed_at_ms >= kNoHoverRetryMs;
  if (plugin_hover_cache_.Matches(path, query_line, query_column) && !retry_no_answer) {
    switch (plugin_hover_cache_.state) {
      case PluginHoverCache::State::Resolved:
        answer = plugin_hover_cache_.result;
        break;
      case PluginHoverCache::State::Kickoff:
      case PluginHoverCache::State::Pending:
      case PluginHoverCache::State::Failed:
      case PluginHoverCache::State::Empty:
        return std::nullopt;
    }
  } else {
    plugin_hover_cache_.path = path;
    plugin_hover_cache_.line = query_line;
    plugin_hover_cache_.column = query_column;
    plugin_hover_cache_.state = PluginHoverCache::State::Kickoff;
    plugin_hover_cache_.result = {};
    plugin_hover_cache_.server_ended = false;
    ++plugin_hover_cache_.generation;
    return std::nullopt;
  }

  return EditorHoverTarget{
      .kind = EditorHoverTarget::Kind::Plugin,
      .anchor_rect = RectOfText(hover, *text_column, editor::TextLayout::NextTextColumn(hover.text, *text_column)),
      .blame_line_index = 0,
      .diagnostic = std::nullopt,
      .plugin_hover = std::move(answer.text),
      .markdown = std::move(answer.markdown),
      .text = DescribedText(hover),
  };
}

std::optional<EditorHoverTarget> WorkspaceShell::DebugValueHoverTarget(const HoverRow& hovered, float x) const {
  if (!DebugEnabled()) {
    LogHoverGate("debug-disabled");
    return std::nullopt;
  }
  if (!IsDebugSessionStopped()) {
    LogHoverGate("not-stopped");
    return std::nullopt;
  }
  if (hovered.surface != TabEntry::Kind::Editor || hovered.viewport->dirty()) {
    LogHoverGate("not-a-saved-editor");
    return std::nullopt;
  }
  const HoverTargetsViewModel hover_targets_vm =
      RenderViewModelBuilder(context_).BuildHoverTargets(true);
  if (hover_targets_vm.debug_execution == nullptr || hover_targets_vm.debug_hover == nullptr) {
    LogHoverGate("vm-debug-state-null");
    return std::nullopt;
  }
  const DebugExecutionView& execution = *hover_targets_vm.debug_execution;
  const DebugStackFrameView* frame = execution.FocusedFrame();
  if (frame == nullptr) {
    LogHoverGate("no-focused-frame");
    return std::nullopt;
  }
  if (hovered.viewport->path_key() != execution.FocusedPathNormalized()) {
    LogHoverGate("file-not-focused-frame");
    return std::nullopt;
  }

  const std::optional<std::size_t> text_column = HoveredTextColumn(hovered, x);
  if (!text_column.has_value()) {
    return std::nullopt;
  }

  const editor::TextLayout::ByteRange range =
      editor::TextLayout::IdentifierRangeAt(hovered.text, *text_column);
  if (range.empty()) {
    return std::nullopt;
  }
  std::string expression(hovered.text.substr(range.start, range.end - range.start));

  const DebugHoverModel& hover = *hover_targets_vm.debug_hover;
  const int frame_id = frame->id;
  switch (hover.Classify(frame_id, expression)) {
    case DebugHoverModel::Lookup::Hit:
      LogHoverGate("cache-hit -> popup", expression);
      break;
    case DebugHoverModel::Lookup::Pending:
      LogHoverGate("cache-pending", expression);
      return std::nullopt;
    case DebugHoverModel::Lookup::Failed:
      LogHoverGate("cache-failed", expression);
      return std::nullopt;
    case DebugHoverModel::Lookup::Miss:
      LogHoverGate("cache-miss -> kickoff", expression);
      pending_hover_eval_ = PendingHoverEval{frame_id, std::move(expression), true};
      return std::nullopt;
  }

  return EditorHoverTarget{
      .kind = EditorHoverTarget::Kind::DebugValue,
      .anchor_rect = RectOfText(hovered, range.start, range.end),
      .blame_line_index = 0,
      .diagnostic = std::nullopt,
      .plugin_hover = std::nullopt,
      .debug_value = DebugHoverValue{.value = hover.value, .type = hover.type},
      .text = DescribedText(hovered),
  };
}

bool WorkspaceShell::HoverCardStillApplies(const EditorHoverTarget& target) const {
  if (target.kind == EditorHoverTarget::Kind::Blame) {
    return true;
  }
  const float x = target.anchor_rect.x + target.anchor_rect.w * 0.5f;
  const float y = target.anchor_rect.y + target.anchor_rect.h * 0.5f;
  const std::optional<HoverRow> row = HoverRowAtPosition(x, y);
  if (!row.has_value()) {
    return false;
  }
  if (target.kind == EditorHoverTarget::Kind::Diagnostic) {
    const auto standing = DiagnosticHoverTarget(*row, x, y);
    return standing.has_value() && standing->diagnostic == target.diagnostic;
  }
  return DescribedText(*row) == target.text;
}

std::optional<EditorHoverTarget> WorkspaceShell::EditorHoverTargetAtPosition(
    float x,
    float y) const {
  util::PerformanceTrace::Scope perf_scope("WorkspaceShell::EditorHoverTargetAtPosition");
  if (const editor::EditorBlameLine* blame_line = editor_blame_overlay_service_.LineAtPosition(x, y);
      blame_line != nullptr && blame_line->interactive) {
    return EditorHoverTarget{
        .kind = EditorHoverTarget::Kind::Blame,
        .anchor_rect = blame_line->rect,
        .blame_line_index = blame_line->line_index,
        .diagnostic = std::nullopt,
        .plugin_hover = std::nullopt,
    };
  }

  const std::optional<HoverRow> row = HoverRowAtPosition(x, y);
  if (!row.has_value()) {
    return std::nullopt;
  }
  if (auto diagnostic = DiagnosticHoverTarget(*row, x, y); diagnostic.has_value()) {
    if (const auto symbol = PluginHoverTarget(*row, x); symbol.has_value() && symbol->plugin_hover.has_value()) {
      diagnostic->plugin_hover = symbol->plugin_hover;
    }
    return diagnostic;
  }
  if (const auto debug_value = DebugValueHoverTarget(*row, x); debug_value.has_value()) {
    return debug_value;
  }
  return PluginHoverTarget(*row, x);
}

std::optional<editor::CodeLensDecoration> WorkspaceShell::CodeLensAtPosition(float x,
                                                                             float y) const {
  util::PerformanceTrace::Scope perf_scope("WorkspaceShell::CodeLensAtPosition");
  const std::optional<HoverRow> hover = HoverRowAtPosition(x, y);
  if (!hover.has_value() || hover->decorations == nullptr) {
    return std::nullopt;
  }
  std::vector<editor::EolDecorationSegment> segments;
  std::optional<editor::CodeLensDecoration> hit;
  ForEachLineCodeLens(editor_text_renderer_, *hover->viewport, hover->pane, *hover->decorations, hover->row, segments,
                      [&](const editor::CodeLensDecoration& lens, const SDL_FRect& rect) {
                        if (!hit.has_value() && Contains(rect, x, y)) {
                          hit = lens;
                        }
                      });
  return hit;
}

}
