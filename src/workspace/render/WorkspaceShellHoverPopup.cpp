#include "workspace/render/HoverCardPaint.h"
#include "workspace/UiMetrics.h"
#include "workspace/assist/AssistHost.h"
#include "workspace/render/WorkspaceShellRenderPrimitives.h"

#include "workspace/render/EditorHoverCardLayout.h"
#include "workspace/render/HoverCardLimits.h"
#include "workspace/render/MarkdownHoverCard.h"
#include "workspace/lsp/HoverPresentation.h"
#include "workspace/ToolbarTooltip.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <span>
#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "editor/DiagnosticsRender.h"
#include "util/PerformanceTrace.h"
#include "util/StringUtil.h"
#include "workspace/FileUri.h"
#include "workspace/lsp/LspFeatureFlags.h"
#include "workspace/lsp/LspProtocol.h"
#include "workspace/lsp/LspViewportPositions.h"
#include "workspace/HoverTextWrap.h"
#include "workspace/render/RenderViewModelBuilder.h"
#include "workspace/PopupFrame.h"
#include "workspace/WorkspaceLayout.h"

namespace microide::workspace {

using namespace detail;

namespace {

void TruncateHoverText(std::string& text) {
  if (text.size() > kMaxHoverTextBytes) {
    text.resize(util::PreviousUtf8Boundary(text, kMaxHoverTextBytes));
  }
}

constexpr float kEditorHoverPopupHoverMargin = ui::kGapS;
constexpr float kEditorHoverPopupPrimaryActionHitPaddingX = ui::kGapL;
constexpr float kEditorHoverPopupPrimaryActionHitPaddingY = 6.0f;

MarkdownRenderer& HoverMarkdownRenderer() {
  static thread_local MarkdownRenderer renderer;
  return renderer;
}

SDL_FRect HoverPopupHoverZoneRect(const SDL_FRect& anchor_rect, const SDL_FRect& popup_rect) {
  const float left = std::min(anchor_rect.x, popup_rect.x) - kEditorHoverPopupHoverMargin;
  const float top = std::min(anchor_rect.y, popup_rect.y) - kEditorHoverPopupHoverMargin;
  const float right =
      std::max(anchor_rect.x + anchor_rect.w, popup_rect.x + popup_rect.w) +
      kEditorHoverPopupHoverMargin;
  const float bottom =
      std::max(anchor_rect.y + anchor_rect.h, popup_rect.y + popup_rect.h) +
      kEditorHoverPopupHoverMargin;
  return MakeRect(left, top, std::max(0.0f, right - left), std::max(0.0f, bottom - top));
}

}

std::optional<EditorHoverPopupLayout> WorkspaceShell::ActiveEditorHoverPopupLayout()
    const {
  if (MenuSurfaceCapturingMouse()) {
    return std::nullopt;
  }
  const HoverPopupViewModel hover_popup_vm =
      RenderViewModelBuilder(context_).BuildHoverPopup(active_editor_hover_target_.has_value());
  if (!hover_popup_vm.visible || !hover_popup_vm.has_active_target ||
      !active_editor_hover_target_.has_value()) {
    return std::nullopt;
  }

  const auto layout_state = CurrentWorkspaceLayout();
  if (!layout_state.has_value()) {
    return std::nullopt;
  }
  const HoverCardSpace space{.ui = text_renderer_,
                             .code = editor_text_renderer_,
                             .editor_surface = layout_state->editor_surface};
  const EditorHoverTarget& target = *active_editor_hover_target_;
  switch (target.kind) {
    case EditorHoverTarget::Kind::Blame: {
      const editor::EditorBlameLine* blame_line = editor_blame_overlay_service_.VisibleLine(target.blame_line_index);
      return blame_line != nullptr && blame_line->interactive && RectsEqual(blame_line->rect, target.anchor_rect)
                 ? std::optional(LayOutBlameHoverPopup(space, *blame_line))
                 : std::nullopt;
    }
    case EditorHoverTarget::Kind::Plugin:
      return LayOutPluginHoverPopup(space, target);
    case EditorHoverTarget::Kind::DebugValue:
      return LayOutDebugValueHoverPopup(space, target);
    case EditorHoverTarget::Kind::Diagnostic:
    default:
      return LayOutDiagnosticHoverPopup(space, target);
  }
}

SDL_FRect WorkspaceShell::EditorHoverPopupPrimaryActionHitRect(
    const EditorHoverPopupLayout& popup) const {
  if (!popup.primary_action_rect.has_value()) {
    return {};
  }

  return MakeRect(
      popup.primary_action_rect->x - kEditorHoverPopupPrimaryActionHitPaddingX,
      popup.primary_action_rect->y - kEditorHoverPopupPrimaryActionHitPaddingY,
      popup.primary_action_rect->w + kEditorHoverPopupPrimaryActionHitPaddingX * 2.0f,
      popup.primary_action_rect->h + kEditorHoverPopupPrimaryActionHitPaddingY * 2.0f);
}

bool WorkspaceShell::EditorHoverPopupPrimaryActionHovered(float x, float y) const {
  const auto popup = ActiveEditorHoverPopupLayout();
  return popup.has_value() && popup->primary_action_rect.has_value() &&
         Contains(EditorHoverPopupPrimaryActionHitRect(*popup), x, y);
}

void WorkspaceShell::LayOutTwoBlockHoverCard(CardPaint& card,
                                             const SDL_FRect& area,
                                             std::string_view title,
                                             std::string_view content,
                                             std::size_t max_title_lines,
                                             std::size_t max_content_lines) const {
  float text_y = area.y;
  const float text_width = std::max(0.0f, area.w);
  const auto title_lines = title.empty()
                               ? std::vector<std::string>{}
                               : WrapEditorHoverPopupText(text_renderer_, title, text_width, max_title_lines);
  const auto content_lines = content.empty()
                                 ? std::vector<std::string>{}
                                 : WrapEditorHoverPopupText(text_renderer_, content, text_width, max_content_lines);
  card.Lines(text_renderer_, area.x, &text_y, theme_.text_secondary, title_lines, kEditorHoverPopupLineGap);
  if (!title_lines.empty() && !content_lines.empty()) {
    text_y += kEditorHoverPopupSectionGap;
  }
  card.Lines(text_renderer_, area.x, &text_y, theme_.text_primary, content_lines, kEditorHoverPopupLineGap);
}

void WorkspaceShell::LayOutEditorHoverCard(const EditorHoverPopupLayout& popup, CardPaint& card) const {
  card.Open(popup.rect, CardStyle::Overlay);
  const float text_x = popup.rect.x + kEditorHoverPopupPadding;
  const float text_width = std::max(0.0f, popup.rect.w - kEditorHoverPopupPadding * 2.0f);
  float text_y = popup.rect.y + kEditorHoverPopupPadding;

  if (popup.kind == EditorHoverTarget::Kind::Blame) {
    const editor::EditorBlameLine* blame_line = editor_blame_overlay_service_.VisibleLine(popup.blame_line_index);
    if (blame_line != nullptr) {
      const auto summary_lines =
          WrapEditorHoverPopupText(text_renderer_, blame_line->summary, text_width, kEditorHoverPopupMaxSummaryLines);
      card.Text(text_x, text_y, theme_.text_primary,
                text_renderer_.TruncateToWidthEphemeralView(blame_line->author, text_width));
      text_y += text_renderer_.LineHeight() + kEditorHoverPopupLineGap;
      card.Text(text_x, text_y, theme_.text_secondary,
                text_renderer_.TruncateToWidthEphemeralView(blame_line->date, text_width));
      if (!summary_lines.empty()) {
        text_y += text_renderer_.LineHeight() + kEditorHoverPopupSectionGap;
        card.Lines(text_renderer_, text_x, &text_y, theme_.text_primary, summary_lines, kEditorHoverPopupLineGap);
      }
    }
  } else if (popup.kind == EditorHoverTarget::Kind::Plugin && popup.markdown != nullptr) {
    LayOutMarkdownHoverCard(*popup.markdown, HoverCardFonts{.ui = text_renderer_, .code = editor_text_renderer_},
                            theme_, popup.rect, card);
  } else if (popup.kind == EditorHoverTarget::Kind::Plugin && popup.plugin_hover.has_value()) {
    LayOutTwoBlockHoverCard(card, MakeRect(text_x, text_y, text_width, 0.0f), popup.plugin_hover->title,
                            popup.plugin_hover->content, kEditorHoverPopupMaxPluginTitleLines,
                            kEditorHoverPopupMaxPluginContentLines);
  } else if (popup.kind == EditorHoverTarget::Kind::DebugValue && popup.debug_value.has_value()) {
    LayOutTwoBlockHoverCard(card, MakeRect(text_x, text_y, text_width, 0.0f), popup.debug_value->type,
                            popup.debug_value->value, kEditorHoverPopupMaxPluginTitleLines,
                            kEditorHoverPopupMaxPluginContentLines);
  } else if (popup.diagnostic.has_value()) {
    const SDL_Color severity_color = editor::DiagnosticSeverityColor(theme_, popup.diagnostic->severity);
    const auto message_lines =
        WrapEditorHoverPopupText(text_renderer_, popup.diagnostic->message, text_width, kEditorHoverPopupMaxDiagnosticLines);
    card.Text(text_x, text_y, severity_color,
              text_renderer_.TruncateToWidthEphemeralView(DiagnosticSeverityLabel(popup.diagnostic->severity),
                                                          text_width));
    if (!message_lines.empty()) {
      text_y += text_renderer_.LineHeight() + kEditorHoverPopupSectionGap;
      card.Lines(text_renderer_, text_x, &text_y, theme_.text_primary, message_lines, kEditorHoverPopupLineGap);
    } else {
      text_y += text_renderer_.LineHeight();
    }
    if (popup.plugin_hover.has_value()) {
      card.FillHairline(MakeRect(popup.rect.x + 1.0f, std::floor(text_y + kEditorHoverPopupSectionGap * 0.5f),
                         popup.rect.w - 2.0f, 1.0f),
                theme_.border);
      text_y += kEditorHoverPopupSectionGap;
      LayOutTwoBlockHoverCard(card, MakeRect(text_x, text_y, text_width, 0.0f), popup.plugin_hover->title,
                              popup.plugin_hover->content, kEditorHoverPopupMaxPluginTitleLines,
                              kEditorHoverPopupMaxPluginContentLines);
    }
  }

  if (popup.primary_action_rect.has_value()) {
    card.button = CardButtonPaint{
        .rect = *popup.primary_action_rect,
        .label = popup.kind == EditorHoverTarget::Kind::Diagnostic ? util::StaticText("Quick Fix")
                                                                   : util::StaticText("Copy SHA"),
        .hovered = last_mouse_position_valid_ && EditorHoverPopupPrimaryActionHovered(last_mouse_x_, last_mouse_y_),
    };
    if (popup.kind == EditorHoverTarget::Kind::Diagnostic) {
      const float hint_x = popup.primary_action_rect->x + popup.primary_action_rect->w + kEditorHoverPopupGap;
      const float hint_y =
          popup.primary_action_rect->y + (popup.primary_action_rect->h - text_renderer_.LineHeight()) * 0.5f;
      card.Text(hint_x, hint_y, theme_.text_secondary, kQuickFixShortcutHint);
    }
  }
}

void WorkspaceShell::UpdateEditorHover(float x, float y) {
  util::PerformanceTrace::Scope perf_scope("WorkspaceShell::UpdateEditorHover");
  const std::optional<WorkspaceLayout> hovered_layout = CurrentWorkspaceLayout();
  if (MenuSurfaceCapturingMouse() ||
      (hovered_layout.has_value() && OverFloatingSidebarPanel(*hovered_layout, x, y))) {
    active_editor_hover_target_.reset();
    editor_hover_refresh_pending_ = false;
    return;
  }
  if (InteractionState::CaretHover& pin = context_.interaction_state.caret_hover; pin.active) {
    const editor::TextViewport* viewport = ActiveEditableViewport();
    const bool pointer_moved = last_mouse_position_valid_ &&
                               (!pin.pointer_valid || x != pin.pointer_x || y != pin.pointer_y);
    std::optional<SDL_FPoint> caret;
    if (viewport != nullptr && viewport == pin.viewport && viewport->cursor_line() == pin.line &&
        viewport->cursor_column() == pin.column && !pointer_moved) {
      const std::size_t row = viewport->cursor_visual_row();
      const bool on_screen = !ActiveTabIsEditor() || (row >= viewport->scroll_line() &&
                                                      row < viewport->scroll_line() + viewport->visible_lines() &&
                                                      viewport->cursor_visual_column() >= viewport->horizontal_scroll());
      if (hovered_layout.has_value() && on_screen) {
        if (const std::optional<SDL_FRect> area = ActiveEditorCaretRect(*hovered_layout); area.has_value()) {
          caret = SDL_FPoint{area->x + 0.5f * area->w, area->y + 0.5f * area->h};
        }
      }
    }
    if (caret.has_value()) {
      x = caret->x;
      y = caret->y;
    } else {
      pin.active = false;
    }
  }
  const std::optional<EditorHoverTarget> previous_target = active_editor_hover_target_;
  pending_hover_eval_.valid = false;
  auto target = [&]() -> std::optional<EditorHoverTarget> {
    util::PerformanceTrace::Scope scope("WorkspaceShell::UpdateEditorHover::TargetAtPosition");
    return EditorHoverTargetAtPosition(x, y);
  }();
  if (pending_hover_eval_.valid) {
    debug_service_.EvaluateHover(pending_hover_eval_.frame_id, pending_hover_eval_.expression);
    pending_hover_eval_.valid = false;
  }
  if (plugin_hover_cache_.state == PluginHoverCache::State::Kickoff) {
    KickOffPluginHover(plugin_hover_cache_.path, plugin_hover_cache_.line,
                       plugin_hover_cache_.column);
    if (plugin_hover_cache_.state != PluginHoverCache::State::Pending) {
      target = EditorHoverTargetAtPosition(x, y);
    }
  }
  const auto pointer_keeps_card = [&](const EditorHoverPopupLayout& card) {
    return (Contains(card.rect, x, y) || Contains(HoverPopupHoverZoneRect(card.anchor_rect, card.rect), x, y)) &&
           HoverCardStillApplies(*previous_target);
  };
  if (target.has_value()) {
    const bool same_card = previous_target.has_value() &&
                           previous_target->kind == target->kind &&
                           previous_target->diagnostic == target->diagnostic &&
                           RectsEqual(previous_target->anchor_rect, target->anchor_rect);
    if (previous_target.has_value() && *previous_target != *target && !same_card &&
        previous_target->kind == EditorHoverTarget::Kind::Diagnostic) {
      if (const auto sticky = ActiveEditorHoverPopupLayout();
          sticky.has_value() && sticky->primary_action_rect.has_value() && pointer_keeps_card(*sticky)) {
        return;
      }
    }
    if (!previous_target.has_value() || *previous_target != *target) {
      ++editor_hover_target_generation_;
    }
    active_editor_hover_target_ = *target;
    return;
  }

  if (const auto popup = ActiveEditorHoverPopupLayout();
      popup.has_value() && previous_target.has_value() && pointer_keeps_card(*popup)) {
    return;
  }

  if (previous_target.has_value()) {
    ++editor_hover_target_generation_;
    if (plugin_hover_cache_.state == PluginHoverCache::State::Resolved ||
        plugin_hover_cache_.state == PluginHoverCache::State::Failed) {
      plugin_hover_cache_.state = PluginHoverCache::State::Empty;
      ++plugin_hover_cache_.generation;
    }
  }
  active_editor_hover_target_.reset();
}

void WorkspaceShell::KickOffPluginHover(const std::filesystem::path& path, std::size_t line,
                                        std::size_t column) {
  plugin_hover_cache_.state = PluginHoverCache::State::Pending;
  const std::uint64_t generation = plugin_hover_cache_.generation;
  plugin_runtime_.Host().QueryHoverAsync(
      path, line, column,
      [this, generation](bool ok, plugin::PluginHost::HoverResult result) {
        if (plugin_hover_cache_.state != PluginHoverCache::State::Pending ||
            plugin_hover_cache_.generation != generation) {
          return;
        }
        if (ok) {
          TruncateHoverText(result.title);
          TruncateHoverText(result.content);
          plugin_hover_cache_.state = PluginHoverCache::State::Resolved;
          plugin_hover_cache_.result = HoverAnswer{.text = std::move(result)};
          QueueEditorHoverRefresh();
          RequestPreparedFrame();
          return;
        }
        KickOffLspHover(plugin_hover_cache_.path, plugin_hover_cache_.line,
                        plugin_hover_cache_.column);
      });
}

void WorkspaceShell::KickOffLspHover(const std::filesystem::path& path, std::size_t line,
                                     std::size_t column) {
  const auto fail = [&]() {
    plugin_hover_cache_.state = PluginHoverCache::State::Failed;
    plugin_hover_cache_.failed_at_ms = SDL_GetTicks();
    QueueEditorHoverRefresh();
    RequestPreparedFrame();
  };
  const auto get_setting = [this](std::string_view id) { return GetSettingValue(id); };
  if (!LspFeatureEnabled(get_setting, "lsp.hover.enabled")) {
    fail();
    return;
  }
  editor::TextViewport* viewport = ShownViewportOf(path);
  if (viewport == nullptr) {
    fail();
    return;
  }
  std::string language_id;
  LspClient* client = LspClientForViewport(*viewport, &language_id);
  if (client == nullptr) {
    fail();
    return;
  }
  EnsureLspDocumentOpen(*viewport, *client, language_id);
  const std::size_t line0 = line > 0 ? line - 1 : 0;
  const std::size_t byte_column = column > 0 ? column - 1 : 0;
  const lsp_encoding::PositionEncoding encoding = LspEncodingForClient(*client);
  const std::uint64_t generation = plugin_hover_cache_.generation;
  client->RequestHoverAsync(
      FileUriForPath(path), ByteColumnToLspPosition(*viewport, line0, byte_column, encoding),
      [this, generation, ticket = BeginTrackedLspRequest()](LspResult<util::JsonValue> result) {
        if (plugin_hover_cache_.state != PluginHoverCache::State::Pending ||
            plugin_hover_cache_.generation != generation) {
          return;
        }
        std::string content =
            result.has_value() ? lsp_protocol::ParseHoverContents(*result) : std::string{};
        if (content.empty()) {
          plugin_hover_cache_.state = PluginHoverCache::State::Failed;
          plugin_hover_cache_.failed_at_ms = SDL_GetTicks();
          plugin_hover_cache_.server_ended = result.outcome == LspRequestOutcome::kUnavailable;
        } else {
          TruncateHoverText(content);
          auto markdown = std::make_shared<HoverPresentation>();
          PresentHover(HoverMarkdownRenderer(), content, ActionChord(ActionId::GoToDefinition, ResolvedKeybindings()),
                       *markdown);
          plugin::PluginHost::HoverResult text;
          text.content = markdown->PlainText();
          plugin_hover_cache_.result = HoverAnswer{.text = std::move(text), .markdown = std::move(markdown)};
          plugin_hover_cache_.state = PluginHoverCache::State::Resolved;
        }
        QueueEditorHoverRefresh();
        RequestPreparedFrame();
      });
}

std::optional<WorkspaceShell::EditorBlamePopupLayout> WorkspaceShell::ActiveEditorBlamePopupLayout()
    const {
  const auto popup = ActiveEditorHoverPopupLayout();
  if (!popup.has_value() || popup->kind != EditorHoverTarget::Kind::Blame ||
      !popup->primary_action_rect.has_value()) {
    return std::nullopt;
  }

  return EditorBlamePopupLayout{
      .line_index = popup->blame_line_index,
      .rect = popup->rect,
      .copy_sha_rect = *popup->primary_action_rect,
  };
}

void WorkspaceShell::ShowSignatureHelpPopup(SignatureHelpView view) {
  const editor::TextViewport* viewport = ActiveEditableViewport();
  if (viewport == nullptr || viewport->path().empty() || view.empty()) {
    if (active_signature_help_.has_value()) {
      active_signature_help_.reset();
      RequestPreparedFrame();
    }
    return;
  }
  const std::size_t line = viewport->cursor_line();
  const std::size_t column = viewport->cursor_column();
  active_signature_help_ = SignatureHelpPopup{
      .view = std::move(view),
      .path = viewport->path(),
      .cursor_line = line,
      .cursor_column = column,
      .open_paren = editor::TextPosition{line, OpenParenColumn(assist::LineViewAt(*viewport, line), column)},
  };
  RequestPreparedFrame();
}

void WorkspaceShell::MaybeExpireSignatureHelp() {
  if (!active_signature_help_.has_value()) {
    return;
  }
  const editor::TextViewport* viewport = ActiveEditableViewport();
  const bool still_valid = viewport != nullptr &&
                           viewport->path() == active_signature_help_->path &&
                           viewport->cursor_line() == active_signature_help_->cursor_line &&
                           viewport->cursor_column() == active_signature_help_->cursor_column;
  if (!still_valid) {
    active_signature_help_.reset();
    RequestPreparedFrame();
  }
}


}
