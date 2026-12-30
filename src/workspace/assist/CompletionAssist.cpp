#include "workspace/assist/CompletionAssist.h"

#include <algorithm>
#include <utility>

#include "editor/CompletionFilter.h"
#include "editor/EditTypes.h"
#include "editor/SnippetEngine.h"
#include "util/StringUtil.h"
#include "workspace/FileUri.h"
#include "workspace/SettingFlags.h"
#include "workspace/lsp/LspFeatureFlags.h"
#include "workspace/lsp/LspViewportPositions.h"
#include "util/ErrorOut.h"

namespace microide::workspace {

namespace {

using editor::PositionBefore;


editor::TextPosition RemapAcrossEdit(editor::TextPosition position,
                                     const CompletionAdditionalEdit& edit) {
  const std::size_t newlines =
      static_cast<std::size_t>(std::count(edit.new_text.begin(), edit.new_text.end(), '\n'));
  const std::size_t last_segment =
      edit.new_text.size() - (newlines == 0 ? 0 : edit.new_text.rfind('\n') + 1);
  if (position.line == edit.range.end.line) {
    const std::size_t tail = position.column - edit.range.end.column;
    return editor::TextPosition{
        edit.range.start.line + newlines,
        (newlines == 0 ? edit.range.start.column + last_segment : last_segment) + tail};
  }
  const std::size_t removed_lines = edit.range.end.line - edit.range.start.line;
  return editor::TextPosition{position.line + newlines - removed_lines, position.column};
}

editor::SelectionRange ApplyCompletionAdditionalEdits(
    editor::TextViewport& viewport,
    const std::vector<CompletionAdditionalEdit>& edits,
    editor::SelectionRange insertion) {
  std::vector<const CompletionAdditionalEdit*> ordered;
  ordered.reserve(edits.size());
  for (const CompletionAdditionalEdit& edit : edits) {
    const bool above = !PositionBefore(insertion.start, edit.range.end);
    const bool below = !PositionBefore(edit.range.start, insertion.end);
    if (above || below) {
      ordered.push_back(&edit);
    }
  }
  std::sort(ordered.begin(), ordered.end(),
            [](const CompletionAdditionalEdit* a, const CompletionAdditionalEdit* b) {
              return PositionBefore(b->range.start, a->range.start);
            });
  for (const CompletionAdditionalEdit* edit : ordered) {
    if (!viewport.ReplaceRange(edit->range, edit->new_text)) {
      continue;
    }
    if (!PositionBefore(insertion.start, edit->range.end)) {
      insertion.start = RemapAcrossEdit(insertion.start, *edit);
      insertion.end = RemapAcrossEdit(insertion.end, *edit);
    }
  }
  return insertion;
}

CompletionKind CompletionKindFromLsp(int kind) {
  enum LspKind : int {
    kMethod = 2, kFunction = 3, kConstructor = 4, kField = 5, kVariable = 6, kClass = 7, kInterface = 8,
    kProperty = 10, kEnum = 13, kKeyword = 14, kSnippet = 15, kEnumMember = 20, kConstant = 21, kStruct = 22,
    kTypeParameter = 25,
  };
  switch (kind) {
    case kMethod:
    case kConstructor:
      return CompletionKind::Method;
    case kFunction:
      return CompletionKind::Function;
    case kField:
    case kVariable:
    case kProperty:
    case kEnumMember:
    case kConstant:
      return CompletionKind::Variable;
    case kClass:
    case kInterface:
    case kEnum:
    case kStruct:
    case kTypeParameter:
      return CompletionKind::Type;
    case kKeyword:
      return CompletionKind::Keyword;
    case kSnippet:
      return CompletionKind::Snippet;
    default:
      return CompletionKind::Other;
  }
}

std::optional<std::string_view> TypedToFilter(CompletionSessionState& session, const editor::TextViewport& viewport) {
  if (viewport.has_multiple_carets()) {
    return std::nullopt;
  }
  if (viewport.has_selection()) {
    return !session.selected_text.empty() &&
                   editor::TextViewport::NormalizeRange(*viewport.selection_range()) == session.replacement_range
               ? std::optional(std::string_view())
               : std::nullopt;
  }
  const editor::TextPosition anchor = session.replacement_range.start;
  if (viewport.cursor_line() != anchor.line) {
    return std::nullopt;
  }
  const std::string_view line = assist::LineViewAt(viewport, anchor.line);
  const std::size_t caret = std::min(viewport.cursor_column(), line.size());
  if (caret < anchor.column || util::Utf8IdentifierRunStart(line, caret) > anchor.column) {
    return std::nullopt;
  }
  session.replacement_range.end = editor::TextPosition{anchor.line, caret};
  return line.substr(anchor.column, caret - anchor.column);
}

bool CompletionListUp(const OverlayState& overlay) {
  return overlay.visible && overlay.mode == OverlayMode::Completion;
}

}

CompletionSessionState& CompletionAssist::ResetSession(const editor::TextViewport& viewport,
                                                       bool automatic, const char* source) {
  auto& session = host_.context().current_project_state.overlay.workflow.completion;
  ++request_generation_;
  session.items.clear();
  session.visible.clear();
  session.selected_index = 0;
  session.replacement_range = assist::CompletionReplacementRange(viewport);
  session.request_column = viewport.cursor_column();
  session.query.clear();
  session.selected_text.clear();
  session.is_incomplete = false;
  session.automatic = automatic;
  session.source = source;
  return session;
}

bool CompletionAssist::ShowCompletionOverlay(std::string* error_message) {
  util::ClearError(error_message);
  editor::TextViewport* viewport = host_.ops().active_editable_viewport();
  if (viewport == nullptr || viewport->path().empty()) {
    return false;
  }

  ResetSession(*viewport, false, "lsp");
  RequestCompletions(*viewport, false);
  return true;
}

void CompletionAssist::StartAutomaticCompletion(editor::TextViewport& viewport,
                                                LspClient::CompletionTrigger trigger,
                                                char trigger_character) {
  asked_word_ = AskedWord{.path = viewport.path(),
                          .start = ResetSession(viewport, true, "lsp").replacement_range.start};
  RequestCompletions(viewport, false, trigger, trigger_character);
}

void CompletionAssist::AfterTyping(std::string_view typed) {
  const OverlayState& overlay = host_.context().current_project_state.overlay;
  const bool list_up = CompletionListUp(overlay);
  if (overlay.visible && !list_up) {
    return;
  }
  const AssistHost::Operations& ops = host_.ops();
  editor::TextViewport* viewport = ops.active_editable_viewport();
  if (typed.size() != 1 || viewport == nullptr || viewport->path().empty() ||
      viewport->has_multiple_carets()) {
    if (list_up) {
      FollowCompletionCaret();
    }
    return;
  }
  if (port_.has_completion_provider && !port_.has_completion_provider(viewport->language_id())) {
    if (list_up) {
      FollowCompletionCaret();
    }
    return;
  }
  const char c = typed.front();
  bool server_trigger = false;
  if (LspFeatureEnabled(ops.get_setting_value, "lsp.completion.enabled")) {
    LspClient* client = ops.lsp_client_for_viewport(*viewport, nullptr);
    server_trigger = client != nullptr && client->IsCompletionTriggerCharacter(c);
  }
  if (server_trigger || (port_.plugin_completion_trigger_characters &&
                         port_.plugin_completion_trigger_characters(viewport->language_id())
                                 .find(c) != std::string::npos)) {
    if (list_up) {
      ops.dismiss_overlay(true);
    }
    StartAutomaticCompletion(*viewport,
                             server_trigger ? LspClient::CompletionTrigger::kTriggerCharacter
                                            : LspClient::CompletionTrigger::kInvoked,
                             c);
    return;
  }
  if (list_up) {
    FollowCompletionCaret();
    return;
  }
  if (!util::IsSearchWordByte(c) ||
      !SettingFlagEnabled(ops.get_setting_value("editor.quickSuggestions"),
                          true)) {
    return;
  }
  const editor::TextPosition word = assist::CompletionReplacementRange(*viewport).start;
  const bool begins_the_word = viewport->cursor_column() == word.column + 1;
  if (!begins_the_word && asked_word_ == AskedWord{.path = viewport->path(), .start = word}) {
    return;
  }
  StartAutomaticCompletion(*viewport, LspClient::CompletionTrigger::kInvoked, '\0');
}

void CompletionAssist::RequestCompletions(editor::TextViewport& viewport, bool refresh,
                                          LspClient::CompletionTrigger trigger,
                                          char trigger_character) {
  const std::string language_id = viewport.language_id();
  const std::filesystem::path request_path = viewport.path();

  auto merge = std::make_shared<Merge>();
  merge->language_id = language_id;
  merge->generation = ++request_generation_;
  merge->request_line = viewport.cursor_line();
  merge->request_column = viewport.cursor_column();
  merge->listed = refresh;

  const AssistHost::Operations& ops = host_.ops();
  LspClient* client = ops.lsp_client_for_viewport(viewport, nullptr);
  merge->sources.lsp_authoritative = client != nullptr;
  if (client != nullptr) {
    ops.ensure_lsp_document_open(viewport, *client, language_id);
    const lsp_encoding::PositionEncoding encoding = LspEncodingForClient(*client);
    merge->request_text = assist::LineViewAt(viewport, merge->request_line);
    client->RequestCompletionAsync(
        FileUriForPath(request_path),
        ByteColumnToLspPosition(viewport, merge->request_line, viewport.cursor_column(), encoding),
        [this, request_path, encoding, merge, ticket = host_.ops().begin_tracked_lsp_request()](
            LspResult<LspClient::CompletionList> list) {
          merge->sources.lsp_pending = false;
          merge->sources.lsp_failed = !list.answered();
          if (host_.IsStale(request_path) || merge->generation != request_generation_) {
            return;
          }
          if (list.has_value()) {
            merge->lsp_items = TransformLspCompletions(std::move(list->items), *merge, encoding);
            merge->lsp_incomplete = list->is_incomplete;
          }
          PublishMerge(merge, request_path);
        },
        refresh ? LspClient::CompletionTrigger::kIncomplete : trigger,
        trigger == LspClient::CompletionTrigger::kTriggerCharacter ? trigger_character : '\0');
  } else {
    merge->sources.lsp_pending = false;
  }

  host_.plugins().Host().QueryCompletionsAsync(
      language_id, request_path, viewport.cursor_line() + 1, viewport.cursor_column() + 1,
      trigger_character == '\0' ? std::string() : std::string(1, trigger_character),
      [this, request_path, merge](std::vector<plugin::PluginHost::CompletionCandidate> items,
                                  std::string ) {
        merge->sources.plugin_pending = false;
        if (host_.IsStale(request_path) || merge->generation != request_generation_) {
          return;
        }
        merge->plugin_items = TransformPluginCompletions(std::move(items));
        PublishMerge(merge, request_path);
      });
}

bool CompletionAssist::RefilterCompletion(CompletionSessionState& session,
                                          const editor::TextViewport& viewport,
                                          bool keep_selection) {
  const std::optional<std::string_view> typed = TypedToFilter(session, viewport);
  if (!typed.has_value()) {
    return false;
  }
  const std::optional<std::uint32_t> selected_item =
      keep_selection && session.selected_index < session.visible.size()
          ? std::optional<std::uint32_t>(session.visible[session.selected_index])
          : std::nullopt;
  session.query.assign(*typed);
  editor::RankCompletionCandidates(
      session.items.size(), *typed,
      [&](std::size_t i) { return session.items[i].FilterText(); }, rank_scratch_,
      session.visible);
  session.selected_index = 0;
  if (selected_item.has_value()) {
    const auto it = std::find(session.visible.begin(), session.visible.end(), *selected_item);
    if (it != session.visible.end()) {
      session.selected_index = static_cast<std::size_t>(it - session.visible.begin());
    }
  }
  return true;
}

void CompletionAssist::FollowCompletionCaret() {
  if (!CompletionListUp(host_.context().current_project_state.overlay)) {
    return;
  }
  auto& session = host_.context().current_project_state.overlay.workflow.completion;
  editor::TextViewport* viewport = host_.ops().active_editable_viewport();
  const std::size_t previous_end = session.replacement_range.end.column;
  if (viewport == nullptr || !RefilterCompletion(session, *viewport)) {
    host_.ops().dismiss_overlay(true);
    return;
  }
  const bool word_changed = session.replacement_range.end.column != previous_end;
  if (word_changed && session.is_incomplete && session.source != "snippet") {
    RequestCompletions(*viewport, true);
  } else if (session.visible.empty()) {
    host_.ops().dismiss_overlay(true);
    return;
  }
  host_.ops().request_frame();
}

std::vector<CompletionSessionItem> CompletionAssist::TransformPluginCompletions(
    std::vector<plugin::PluginHost::CompletionCandidate>&& items) const {
  const bool snippets_on = host_.SnippetsEnabled();
  std::vector<CompletionSessionItem> result;
  result.reserve(items.size());
  for (auto& item : items) {
    result.push_back(CompletionSessionItem{
        .label = std::move(item.label),
        .detail = std::move(item.detail),
        .documentation = std::move(item.documentation),
        .insert_text = std::move(item.insert_text),
        .is_snippet = snippets_on && item.is_snippet,
        .kind = item.is_snippet ? CompletionKind::Snippet : CompletionKind::Other,
    });
  }
  return result;
}

std::vector<CompletionSessionItem> CompletionAssist::TransformLspCompletions(
    std::vector<LspClient::CompletionItem>&& items, const Merge& request,
    lsp_encoding::PositionEncoding encoding) const {
  std::vector<CompletionSessionItem> result;
  const bool snippets_on = host_.SnippetsEnabled();
  editor::TextViewport* apply_viewport = host_.ops().active_editable_viewport();
  std::optional<std::pair<LspClient::Range, editor::SelectionRange>> last_range;
  const auto position_when_asked = [&](const LspClient::Position& position) {
    const std::size_t line = static_cast<std::size_t>(std::max(0, position.line));
    const std::string_view text =
        line == request.request_line ? std::string_view(request.request_text) : LspLineView(*apply_viewport, line);
    return editor::TextPosition{line, lsp_encoding::LspCharacterToByteColumn(
                                          text, static_cast<std::size_t>(std::max(0, position.character)), encoding)};
  };
  const auto convert = [&](const LspClient::Range& range) {
    if (!last_range.has_value() || last_range->first != range) {
      last_range.emplace(range, editor::SelectionRange{.start = position_when_asked(range.start),
                                                       .end = position_when_asked(range.end)});
    }
    return last_range->second;
  };
  result.reserve(items.size());
  for (auto& item : items) {
    std::optional<editor::SelectionRange> item_range;
    std::vector<CompletionAdditionalEdit> additional_edits;
    if (apply_viewport != nullptr) {
      if (item.replace_range.has_value()) {
        item_range = convert(*item.replace_range);
      }
      additional_edits.reserve(item.additional_text_edits.size());
      for (auto& [range, new_text] : item.additional_text_edits) {
        additional_edits.push_back(CompletionAdditionalEdit{
            .range = convert(range),
            .new_text = std::move(new_text),
        });
      }
    }
    result.push_back(CompletionSessionItem{
        .label = std::move(item.label),
        .filter_text = std::move(item.filter_text),
        .detail = std::move(item.detail),
        .documentation = std::move(item.documentation),
        .insert_text = std::move(item.insert_text),
        .is_snippet = snippets_on && item.insert_text_format == 2,
        .keeps_own_indentation = item.keeps_own_indentation,
        .replacement_range = item_range,
        .additional_edits = std::move(additional_edits),
        .kind = CompletionKindFromLsp(item.kind),
    });
  }
  return result;
}

void CompletionAssist::PublishMerge(const std::shared_ptr<Merge>& merge,
                                    const std::filesystem::path& request_path) {
  if (host_.IsStale(request_path)) {
    return;
  }
  const bool nothing_yet = merge->lsp_items.empty() && merge->plugin_items.empty();
  const bool refreshes_a_list = merge->listed && merge->sources.lsp_pending;
  if (merge->sources.AnyPending() && (nothing_yet || refreshes_a_list)) {
    return;
  }
  const AssistHost::Operations& ops = host_.ops();
  const OverlayState& overlay = host_.context().current_project_state.overlay;
  const bool list_up = CompletionListUp(overlay);
  if (!list_up && (overlay.visible || merge->listed)) {
    return;
  }
  auto& session = host_.context().current_project_state.overlay.workflow.completion;
  auto& primary = merge->sources.lsp_authoritative ? merge->lsp_items : merge->plugin_items;
  auto& secondary = merge->sources.lsp_authoritative ? merge->plugin_items : merge->lsp_items;
  const auto label_of = [](const CompletionSessionItem& item) -> std::string_view {
    return item.label;
  };
  const bool lsp_answered = !merge->lsp_items.empty();
  if (merge->sources.AnyPending()) {
    session.items = assist_merge::RankedUnion(primary, secondary, label_of);
  } else {
    session.items = assist_merge::RankedUnion(std::move(primary), std::move(secondary), label_of);
  }
  session.is_incomplete = merge->lsp_incomplete;
  session.request_column = merge->request_column;
  session.source = lsp_answered ? "lsp" : "plugin";
  editor::TextViewport* viewport = ops.active_editable_viewport();
  if (viewport == nullptr || !RefilterCompletion(session, *viewport)) {
    if (list_up) {
      ops.dismiss_overlay(true);
    }
    return;
  }
  if (session.visible.empty()) {
    if (merge->sources.AnyPending()) {
      return;
    }
    if (list_up) {
      ops.dismiss_overlay(true);
    }
    if (!session.automatic) {
      host_.ReportEmptyAnswer(merge->sources, merge->language_id, "completion", "No completions");
    }
    return;
  }
  if (!list_up) {
    ops.show_overlay(OverlayMode::Completion);
  }
  merge->listed = true;
  ops.request_frame();
}

bool CompletionAssist::ApplySelectedCompletion() {
  auto& session = host_.context().current_project_state.overlay.workflow.completion;
  if (session.items.empty()) {
    return false;
  }
  const AssistHost::Operations& ops = host_.ops();
  editor::TextViewport* viewport = ops.active_editable_viewport();
  if (viewport == nullptr || viewport->read_only()) {
    return false;
  }

  if (!RefilterCompletion(session, *viewport, true) || session.visible.empty()) {
    return false;
  }
  const CompletionSessionItem& item =
      session.VisibleItem(std::min(session.selected_index, session.visible.size() - 1));
  editor::SelectionRange replacement_range = session.replacement_range;
  if (item.replacement_range.has_value()) {
    replacement_range = *item.replacement_range;
    if (replacement_range.end.line == session.replacement_range.end.line) {
      const std::size_t caret = session.replacement_range.end.column;
      const std::size_t shifted =
          caret >= session.request_column
              ? replacement_range.end.column + (caret - session.request_column)
              : replacement_range.end.column - std::min(replacement_range.end.column,
                                                        session.request_column - caret);
      replacement_range.end.column = std::max(shifted, replacement_range.start.column);
    }
  }
  TabEntry::EditorTabState* const snippet_tab =
      host_.SnippetsEnabled() && item.is_snippet ? ops.active_editor_tab() : nullptr;
  if (snippet_tab != nullptr && snippet_tab->snippet_session.active) {
    editor::CommitSnippetSession(*viewport, snippet_tab->snippet_session);
  }
  const AssistHost::EditSnapshot snapshot = AssistHost::CaptureEditSnapshot(*viewport);
  const bool has_additional_edits = !item.additional_edits.empty();
  if (has_additional_edits) {
    viewport->BeginUndoGroup();
    replacement_range = ApplyCompletionAdditionalEdits(*viewport, item.additional_edits,
                                                       replacement_range);
  }
  const auto finish_group = [&] {
    if (has_additional_edits && viewport->UndoGroupActive()) {
      viewport->EndUndoGroup();
    }
  };
  const auto indentation = item.keeps_own_indentation ? editor::InsertedIndentation::AsWritten
                                                      : editor::InsertedIndentation::UnderTheLine;
  bool inserted = false;
  if (snippet_tab != nullptr) {
    viewport->BeginUndoGroup();
    inserted = editor::ExpandSnippetAtSelection(*viewport, snippet_tab->snippet_session,
                                                replacement_range, item.insert_text, indentation,
                                                host_.SurroundingsOfSnippet(session.selected_text));
    if (!inserted && viewport->UndoGroupActive()) {
      viewport->EndUndoGroup();
    }
  }
  if (!inserted) {
    (void)viewport->ReplaceRange(
        replacement_range,
        editor::IndentInsertedText(*viewport, replacement_range.start, item.insert_text, indentation));
  }
  finish_group();
  if (TabEntry::EditorTabState* tab = ops.active_editor_tab(); tab != nullptr) {
    tab->folding_model->MarkDirty();
  }
  host_.ApplyEditSideEffects(*viewport, snapshot);
  ops.dismiss_overlay(true);
  return true;
}

bool CompletionAssist::ShowInsertSnippetOverlay(std::string* error_message) {
  util::ClearError(error_message);
  if (!host_.SnippetsEnabled()) {
    return util::Fail(error_message, "Snippets are disabled");
  }
  editor::TextViewport* viewport = host_.RequireActiveEditableViewport(error_message);
  if (viewport == nullptr) {
    return false;
  }
  const LanguageContract* contract = host_.languages().Find(viewport->language_id());
  if (contract == nullptr || contract->snippets.empty()) {
    return util::Fail(error_message, "No snippets for this language");
  }
  CompletionSessionState& session = ResetSession(*viewport, false, "snippet");
  if (viewport->has_selection() && !viewport->has_multiple_carets()) {
    session.replacement_range = editor::TextViewport::NormalizeRange(*viewport->selection_range());
    session.selected_text = viewport->SelectedText();
  }
  session.items.reserve(contract->snippets.size());
  for (const auto& sn : contract->snippets) {
    session.items.push_back(CompletionSessionItem{
        .label = sn.label.empty() ? sn.prefix : sn.label,
        .filter_text = sn.prefix,
        .detail = sn.prefix,
        .documentation = {},
        .insert_text = sn.body,
        .is_snippet = true,
        .kind = CompletionKind::Snippet,
    });
  }
  if (!RefilterCompletion(session, *viewport) || session.visible.empty()) {
    session.replacement_range.start = session.replacement_range.end =
        editor::TextPosition{viewport->cursor_line(), viewport->cursor_column()};
    if (!RefilterCompletion(session, *viewport)) {
      return util::Fail(error_message, "Insert Snippet needs one caret");
    }
  }
  host_.ops().show_overlay(OverlayMode::Completion);
  return true;
}

}
