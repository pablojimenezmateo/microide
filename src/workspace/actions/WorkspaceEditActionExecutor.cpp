#include "workspace/actions/ActionHandler.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "editor/BracketScanner.h"
#include "editor/ColumnSelection.h"
#include "editor/ShapingActions.h"
#include "editor/TextViewport.h"
#include "util/JsonFormat.h"
#include "workspace/SettingFlags.h"
#include "workspace/WorkspaceCommandParsing.h"
#include "workspace/WorkspaceTextSearch.h"
#include "workspace/actions/ActionTable.h"
#include "workspace/actions/WorkspaceActionRequests.h"

namespace microide::workspace {

namespace {

using Id = ActionId;
using Outcome = ActionOutcome;

using SecondaryCaret = editor::TextViewportUndoHistory::SecondaryCaret;

bool SettingEnabled(const WorkspaceActionContext& context, std::string_view id, bool default_value) {
  return SettingFlagEnabled(context.GetSettingValue(id), default_value);
}

Outcome ToggleCapability(const ActionCall& call) {
  call.context.ToggleEditorEssentialsCapability(call.id);
  return Outcome::Handled();
}

Outcome CopySelection(const ActionCall& call) {
  bool whole_line = false;
  const std::string text = call.context.CopySelectionText(&whole_line);
  if (!text.empty()) {
    call.context.WriteClipboardText(text);
    call.context.WritePrimarySelectionText(text);
    call.context.RememberLineClipboardCopy(text, whole_line);
  }
  return Outcome::Handled();
}

Outcome CopySelectionWithContext(const ActionCall& call) {
  if (const std::optional<std::string> text = call.context.SelectionTextWithContext()) {
    call.context.WriteClipboardText(*text);
    call.context.WritePrimarySelectionText(*text);
  }
  return Outcome::Handled();
}

Outcome TakeReference(const ActionCall& call) {
  const bool into_terminal = call.id == Id::TerminalInsertReference;
  const std::optional<std::string> reference = call.context.ActiveEditorReference(into_terminal);
  if (!reference.has_value()) {
    return Outcome::Rejected("The active tab has no file to refer to");
  }
  if (into_terminal) {
    return Outcome::HandledIf(call.context.TypeIntoActiveTerminal(*reference + " "),
                              "No terminal is running to take the reference");
  }
  call.context.WriteClipboardText(*reference);
  return Outcome::Handled();
}

Outcome InsertText(const ActionCall& call) {
  std::string text = JoinCommandArguments(call.args, 0);
  if (text.empty()) {
    return Outcome::Handled();
  }
  const editor::TextViewport* target = call.context.ActiveNavigableViewport();
  const std::uint64_t refused_before = target != nullptr ? target->refused_edits() : 0;
  call.context.InsertText(std::move(text));
  const bool refused = target != nullptr && call.context.ActiveNavigableViewport() == target &&
                       target->refused_edits() > refused_before;
  return Outcome::HandledIf(!refused, "Cannot edit in read-only editor");
}

template <auto viewport_of, bool (*move)(editor::TextViewport&)>
Outcome MoveCarets(const ActionCall& call) {
  editor::TextViewport* viewport = (call.context.*viewport_of)();
  if (viewport != nullptr && move(*viewport)) {
    call.context.NotifyEditorCaretMoved();
  }
  return Outcome::Handled();
}

bool JumpToMatchingBracket(editor::TextViewport& viewport) {
  const auto match = editor::FindBracketMatch(viewport, viewport.cursor_line(), viewport.cursor_column());
  if (!match) {
    return false;
  }
  if (match->caret_at_opener) {
    viewport.JumpCursorTo(match->close_line, match->close_column, false);
  } else {
    viewport.JumpCursorTo(match->open_line, match->open_column, false);
  }
  return true;
}

template <editor::ColumnSelectDirection direction>
bool StepColumn(editor::TextViewport& viewport) {
  const editor::ColumnSelectionState before = viewport.column_selection();
  const editor::TextPosition caret{viewport.cursor_line(), viewport.cursor_visual_column()};
  const std::size_t first = before.active ? std::min(before.anchor.line, before.cursor.line) : caret.line;
  const std::size_t last = before.active ? std::max(before.anchor.line, before.cursor.line) : caret.line;
  const editor::ColumnSelectionState after = editor::StepColumnSelection(
      before, direction, caret, viewport.line_count(), viewport.MaxVisualWidthInSpan(first, last));
  viewport.SetBoxSelectionVisual(after.anchor.line, after.anchor.column, after.cursor.line, after.cursor.column);
  viewport.SetColumnSelection(after);
  return true;
}

bool ExpandSelection(editor::TextViewport& viewport) { return viewport.ExpandSelection(); }
bool ShrinkSelection(editor::TextViewport& viewport) { return viewport.ShrinkSelection(); }
bool AddCaretAbove(editor::TextViewport& viewport) { return viewport.AddCaretVertical(-1); }
bool AddCaretBelow(editor::TextViewport& viewport) { return viewport.AddCaretVertical(1); }
bool AddCaretsToLineEnds(editor::TextViewport& viewport) { return viewport.AddCaretsAtSelectedLineEnds(); }

template <bool (*shape)(editor::TextViewport&)>
Outcome Shape(const ActionCall& call) {
  editor::TextViewport* viewport = call.context.ActiveEditableViewport();
  const char* gate = ShapingActionGateSettingKey(call.id);
  if (viewport != nullptr && (gate == nullptr || SettingEnabled(call.context, gate, true)) && shape(*viewport)) {
    call.context.NotifyEditorViewportChanged(true);
  }
  return Outcome::Handled();
}

bool ToggleLineComment(editor::TextViewport& viewport) {
  const editor::LanguageContractView& language = viewport.language_contract_view();
  return editor::ToggleLineComment(
      viewport, language.line_comment.empty() ? std::string_view("//") : std::string_view(language.line_comment));
}

bool ToggleBlockComment(editor::TextViewport& viewport) {
  const editor::LanguageContractView& language = viewport.language_contract_view();
  const bool has_block = !language.block_comment_open.empty() && !language.block_comment_close.empty();
  return editor::ToggleBlockComment(viewport,
                                    has_block ? std::string_view(language.block_comment_open) : std::string_view("/*"),
                                    has_block ? std::string_view(language.block_comment_close) : std::string_view("*/"));
}

bool CopyLinesDown(editor::TextViewport& viewport) { return editor::CopyLines(viewport, true); }
bool CopyLinesUp(editor::TextViewport& viewport) { return editor::CopyLines(viewport, false); }
bool SortAscending(editor::TextViewport& viewport) { return editor::SortLines(viewport, true); }
bool SortDescending(editor::TextViewport& viewport) { return editor::SortLines(viewport, false); }

bool ChangeFolds(ActionId id, editor::FoldingModel& model, const editor::TextViewport& viewport) {
  if (id == Id::FoldAll) {
    model.ResolveAllFolds(viewport.lines(), &viewport);
    return model.CollapseAllResolved();
  }
  const std::optional<editor::FoldRange> target = model.InnermostFoldContaining(viewport.cursor_line());
  if (!target.has_value()) {
    return false;
  }
  return id == Id::Fold     ? model.Collapse(target->opener_line)
         : id == Id::Unfold ? model.Expand(target->opener_line)
                            : model.ToggleFold(target->opener_line);
}

Outcome Fold(const ActionCall& call) {
  auto* model = call.context.EnsureActiveFoldingModelFresh();
  const editor::TextViewport* viewport = call.context.ActiveNavigableViewport();
  if (model != nullptr && viewport != nullptr && ChangeFolds(call.id, *model, *viewport)) {
    call.context.NotifyEditorViewportChanged(false);
  }
  return Outcome::Handled();
}

Outcome UnfoldAll(const ActionCall& call) {
  auto* model = call.context.EnsureActiveFoldingModelFresh();
  if (model != nullptr && model->has_any_collapsed_fold()) {
    model->ExpandAll();
    call.context.NotifyEditorViewportChanged(false);
  }
  return Outcome::Handled();
}

std::optional<editor::SelectionRange> SelectionWithinALine(const editor::TextViewport& viewport) {
  std::optional<editor::SelectionRange> selection = viewport.selection_range();
  if (!selection || selection->start.line != selection->end.line ||
      selection->start.column == selection->end.column || selection->start.line >= viewport.lines().LineCount()) {
    return std::nullopt;
  }
  if (selection->end.column < selection->start.column) {
    std::swap(selection->start.column, selection->end.column);
  }
  return selection->end.column <= viewport.lines().LineView(selection->start.line).size() ? selection : std::nullopt;
}

bool Precedes(const editor::TextPosition& lhs, const editor::TextPosition& rhs) {
  return lhs.line < rhs.line || (lhs.line == rhs.line && lhs.column < rhs.column);
}

std::optional<editor::SelectionRange> LastAddedRange(std::span<const SecondaryCaret> carets,
                                                     const editor::TextPosition& primary) {
  std::optional<editor::SelectionRange> last;
  bool wrapped = false;
  for (const SecondaryCaret& caret : carets) {
    if (!caret.selection_anchor.has_value()) {
      continue;
    }
    const bool before_primary = Precedes(caret.position, primary);
    if (!last.has_value() || (before_primary && !wrapped) ||
        (before_primary == wrapped && Precedes(last->end, caret.position))) {
      last = editor::SelectionRange{*caret.selection_anchor, caret.position};
      wrapped = before_primary;
    }
  }
  return last;
}

editor::SelectionRange WhereToSearchFrom(std::span<const SecondaryCaret> carets, const editor::SelectionRange& primary) {
  const std::optional<editor::SelectionRange> last = LastAddedRange(carets, primary.start);
  if (!last.has_value() || last->start.line != last->end.line) {
    return primary;
  }
  const auto [from, to] = std::minmax(last->start.column, last->end.column);
  return {editor::TextPosition{last->end.line, from}, editor::TextPosition{last->end.line, to}};
}

bool HoldsACaret(std::span<const SecondaryCaret> carets, const editor::SelectionRange& range) {
  return std::any_of(carets.begin(), carets.end(), [&](const SecondaryCaret& caret) {
    return caret.position == range.end && caret.selection_anchor == range.start;
  });
}

std::optional<editor::SelectionRange> NextFreeMatch(const editor::TextViewport& viewport,
                                                    const editor::SelectionRange& primary, std::string_view needle,
                                                    bool case_sensitive) {
  const std::span<const SecondaryCaret> carets = viewport.secondary_caret_range_view();
  editor::SelectionRange seed = WhereToSearchFrom(carets, primary);
  for (std::size_t hops = 0; hops <= carets.size(); ++hops) {
    const auto next = FindNextLiteralMatchAfterSeedWrapOnce(viewport.lines(), seed.start.line, seed.start.column,
                                                            seed.end.column, needle, case_sensitive);
    if (!next.has_value() || (next->line == primary.start.line && next->column == primary.start.column)) {
      return std::nullopt;
    }
    seed = {editor::TextPosition{next->line, next->column},
            editor::TextPosition{next->line, next->column + needle.size()}};
    if (!HoldsACaret(carets, seed)) {
      return seed;
    }
  }
  return std::nullopt;
}

void AddCursorAtEveryMatch(const ActionCall& call, editor::TextViewport& viewport,
                           const editor::SelectionRange& primary, std::string_view needle, bool case_sensitive) {
  const AddCursorMatchScan scan = CollectAddCursorMatchRanges(viewport.lines(), primary.start.line,
                                                              primary.start.column, needle, case_sensitive);
  viewport.SetSecondaryCaretsWithRanges(scan.ranges);
  if (scan.truncated) {
    call.context.Notify(NotificationService::Tone::Warning,
                        "Added cursors at the first " + std::to_string(scan.ranges.size()) + " matches (more remain)");
  }
}

Outcome AddCursorAtMatch(const ActionCall& call) {
  const bool only_next = call.id == Id::AddCursorAtNextMatch;
  editor::TextViewport* viewport = call.context.ActiveEditableViewport();
  if (viewport == nullptr || !SettingEnabled(call.context, "editor.multicursor.add_at_match.enabled", true)) {
    return Outcome::Handled();
  }
  if (!viewport->has_selection()) {
    viewport->SelectWordAtCursor();
    if (only_next) {
      call.context.NotifyEditorCaretMoved();
      return Outcome::Handled();
    }
  }
  const std::optional<editor::SelectionRange> primary = SelectionWithinALine(*viewport);
  if (!primary.has_value()) {
    return Outcome::Handled();
  }
  const std::string needle(viewport->lines()
                               .LineView(primary->start.line)
                               .substr(primary->start.column, primary->end.column - primary->start.column));
  const bool case_sensitive = SettingEnabled(call.context, "editor.search.case_sensitive", false);
  if (!only_next) {
    AddCursorAtEveryMatch(call, *viewport, *primary, needle, case_sensitive);
  } else if (const auto match = NextFreeMatch(*viewport, *primary, needle, case_sensitive)) {
    viewport->AddSecondaryCaretWithRange(*match);
  }
  call.context.Focus(FocusRequestTarget::Editor);
  call.context.NotifyEditorCaretMoved();
  return Outcome::Handled();
}

std::string OpenFileToFormat(const ActionCall& call) {
  if (!call.context.HasProjectRoot()) {
    return "No active project";
  }
  const std::optional<OpenPathRequest> request = BuildOpenPathRequest(call.args, call.context.ProjectRoot());
  if (!request.has_value()) {
    return "format-json requires a valid path";
  }
  Outcome opened = Try([&](std::string* error) { return call.context.OpenPath(request->path, error); },
                       "Could not open file");
  return opened.TakeRejection();
}

std::string DescribeInvalidJson(std::string_view source, const util::JsonFormatResult& result) {
  const std::string_view before = source.substr(0, result.error_offset);
  const std::size_t line = static_cast<std::size_t>(std::count(before.begin(), before.end(), '\n')) + 1;
  const std::size_t column = before.size() - (before.rfind('\n') + 1) + 1;
  return "Invalid JSON (" + std::to_string(line) + ":" + std::to_string(column) + "): " + result.error;
}

std::vector<std::string> SplitLines(std::string_view text) {
  std::vector<std::string> lines;
  for (std::size_t start = 0; start <= text.size();) {
    const std::size_t end = std::min(text.find('\n', start), text.size());
    lines.emplace_back(text.substr(start, end - start));
    start = end + 1;
  }
  return lines;
}

void ReplaceKeepingTheCaret(const ActionCall& call, editor::TextViewport& viewport, std::string_view text) {
  const std::size_t line = viewport.cursor_line();
  const std::size_t column = viewport.cursor_column();
  if (viewport.ReplaceLines(0, viewport.line_count(), SplitLines(text), true)) {
    viewport.JumpCursorTo(std::min(line, viewport.line_count() - 1), column);
    call.context.NotifyEditorViewportChanged(true);
  }
}

Outcome FormatJson(const ActionCall& call) {
  using Tone = NotificationService::Tone;
  if (std::string refusal = call.args.empty() ? std::string() : OpenFileToFormat(call); !refusal.empty()) {
    call.context.Notify(Tone::Error, std::move(refusal));
    return Outcome::Handled();
  }
  editor::TextViewport* viewport = call.context.ActiveEditableViewport();
  if (viewport == nullptr) {
    call.context.Notify(Tone::Warning, "No active buffer to format");
    return Outcome::Handled();
  }
  std::string source;
  viewport->lines().AppendWholeText(source);
  const util::JsonFormatResult formatted = util::FormatJson(
      source, viewport->soft_tabs() ? std::string(viewport->indent_width(), ' ') : std::string("\t"));
  if (!formatted.ok) {
    call.context.Notify(Tone::Error, DescribeInvalidJson(source, formatted));
  } else if (formatted.text != source) {
    ReplaceKeepingTheCaret(call, *viewport, formatted.text);
  }
  return Outcome::Handled();
}

consteval void AddCaretActions(ActionTable<ActionHandler>& table) {
  using Direction = editor::ColumnSelectDirection;
  constexpr auto kEditable = &WorkspaceActionContext::ActiveEditableViewport;
  constexpr auto kNavigable = &WorkspaceActionContext::ActiveNavigableViewport;
  table.Assign(MoveCarets<kNavigable, JumpToMatchingBracket>, {Id::JumpToMatchingBracket});
  table.Assign(MoveCarets<kNavigable, ExpandSelection>, {Id::ExpandSelection});
  table.Assign(MoveCarets<kNavigable, ShrinkSelection>, {Id::ShrinkSelection});
  table.Assign(MoveCarets<kEditable, StepColumn<Direction::Up>>, {Id::ColumnSelectUp});
  table.Assign(MoveCarets<kEditable, StepColumn<Direction::Down>>, {Id::ColumnSelectDown});
  table.Assign(MoveCarets<kEditable, StepColumn<Direction::Left>>, {Id::ColumnSelectLeft});
  table.Assign(MoveCarets<kEditable, StepColumn<Direction::Right>>, {Id::ColumnSelectRight});
  table.Assign(MoveCarets<kEditable, AddCaretAbove>, {Id::AddCursorAbove});
  table.Assign(MoveCarets<kEditable, AddCaretBelow>, {Id::AddCursorBelow});
  table.Assign(MoveCarets<kEditable, AddCaretsToLineEnds>, {Id::AddCursorsToLineEnds});
  table.Assign(AddCursorAtMatch, {Id::AddCursorAtNextMatch, Id::AddCursorAtAllMatches});
}

consteval void AddLineActions(ActionTable<ActionHandler>& table) {
  table.Assign(Shape<ToggleLineComment>, {Id::ToggleLineComment});
  table.Assign(Shape<ToggleBlockComment>, {Id::ToggleBlockComment});
  table.Assign(Shape<editor::MoveLineUp>, {Id::MoveLineUp});
  table.Assign(Shape<editor::MoveLineDown>, {Id::MoveLineDown});
  table.Assign(Shape<CopyLinesDown>, {Id::DuplicateLine});
  table.Assign(Shape<CopyLinesUp>, {Id::CopyLineUp});
  table.Assign(Shape<editor::InsertLineBelow>, {Id::InsertLineBelow});
  table.Assign(Shape<editor::InsertLineAbove>, {Id::InsertLineAbove});
  table.Assign(Shape<editor::DeleteLine>, {Id::DeleteLine});
  table.Assign(Shape<editor::IndentSelection>, {Id::IndentLines});
  table.Assign(Shape<editor::OutdentSelection>, {Id::OutdentLines});
  table.Assign(Shape<editor::JoinLinesAtCarets>, {Id::JoinLines});
  table.Assign(Shape<SortAscending>, {Id::SortLinesAscending});
  table.Assign(Shape<SortDescending>, {Id::SortLinesDescending});
  table.Assign(Shape<editor::ToggleTasks>, {Id::ToggleTask});
}

constexpr ActionTable<ActionHandler> kHandlers = []() consteval {
  using Context = WorkspaceActionContext;
  ActionTable<ActionHandler> table;
  AddCaretActions(table);
  AddLineActions(table);
  table.Assign(Do<&Context::SelectAll>, {Id::SelectAll});
  table.Assign(Do<&Context::Undo>, {Id::Undo});
  table.Assign(Do<&Context::Redo>, {Id::Redo});
  table.Assign(Do<&Context::CutSelection>, {Id::CutSelection});
  table.Assign(Do<&Context::PasteClipboard>, {Id::PasteClipboard});
  table.Assign(CopySelection, {Id::CopySelection});
  table.Assign(CopySelectionWithContext, {Id::CopySelectionWithContext});
  table.Assign(TakeReference, {Id::CopyReference, Id::TerminalInsertReference});
  table.Assign(InsertText, {Id::InsertText});
  table.Assign(FormatJson, {Id::FormatJson});
  table.Assign(Fold, {Id::Fold, Id::Unfold, Id::ToggleFoldAtCursor, Id::FoldAll});
  table.Assign(UnfoldAll, {Id::UnfoldAll});
  table.Assign(ToggleCapability,
               {Id::ToggleEditorFolding, Id::ToggleEditorStickyScroll, Id::ToggleEditorIndentGuides,
                Id::ToggleEditorRenderWhitespace, Id::ToggleEditorBracketMatchHighlight,
                Id::ToggleEditorAutoClosePairs, Id::ToggleEditorSurround, Id::ToggleEditorSmartIndent,
                Id::ToggleEditorToggleComment, Id::ToggleEditorLineOps, Id::ToggleEditorSortLines,
                Id::ToggleEditorAddCursorAtMatch, Id::ToggleEditorOccurrencesHighlight,
                Id::ToggleEditorSearchCaseSensitive, Id::ToggleEditorSnippets, Id::ToggleEditorSaveTrim,
                Id::ToggleEditorSaveEnsureNewline, Id::ToggleEditorAutoDetectIndent});
  return table;
}();

}

ActionHandler EditActionHandler(ActionId id) { return kHandlers[id]; }

}
