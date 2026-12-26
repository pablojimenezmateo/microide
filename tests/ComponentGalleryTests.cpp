#include "TestSupport.h"
#include "TestSupportSdl.h"

#include "architecture/ArchitectureFileScanner.h"
#include "support/SoftwareCanvas.h"

#include "render/GutterGlyphs.h"
#include "render/DrawRecorder.h"
#include "render/PaintElement.h"
#include "render/SurfacePrimitives.h"
#include "render/TextRenderer.h"
#include "render/Theme.h"
#include "workspace/FindWidgetLayout.h"
#include "workspace/MenuPopupGeometry.h"
#include "workspace/PanelHeader.h"
#include "workspace/PickerLayout.h"
#include "workspace/PopupFrame.h"
#include "workspace/SidebarRail.h"
#include "workspace/ToolbarLayout.h"
#include "workspace/UiMetrics.h"
#include "workspace/WorkspaceLayout.h"
#include "workspace/registries/WorkspaceSidebarRegistry.h"
#include "workspace/EmptyStateRow.h"
#include "workspace/render/BottomPanelHeaderPaint.h"
#include "workspace/render/EditorBannerPaint.h"
#include "workspace/render/EmptyStateRowPaint.h"
#include "workspace/render/HoverCardPaint.h"
#include "workspace/render/MarkdownHoverCard.h"
#include "workspace/render/MenuPopupPaint.h"
#include "workspace/render/NotificationToastPaint.h"
#include "workspace/render/MarkdownViewPaint.h"
#include "workspace/markdown/MarkdownBlocks.h"
#include "workspace/markdown/MarkdownViewFrame.h"
#include "workspace/markdown/MarkdownViewService.h"
#include "workspace/render/OverlayPaint.h"
#include "workspace/render/SignatureHelpCard.h"
#include "workspace/assist/SignatureHelpView.h"
#include "workspace/lsp/HoverPresentation.h"
#include "workspace/render/PreparedFrameState.h"
#include "workspace/render/PromptDialogPaint.h"
#include "workspace/render/RenderViewModelBuilder.h"
#include "workspace/render/SidebarListPaint.h"
#include "workspace/render/SidebarRailPaint.h"
#include "workspace/render/StatusBarPaint.h"
#include "workspace/render/ToolbarPaint.h"
#include "workspace/render/WorkspaceShellRenderPrimitives.h"
#include "workspace/services/NotificationService.h"
#include "workspace/services/TabStripService.h"
#include "workspace/state/WorkspaceProjectState.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <span>
#include <regex>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace microide::tests {
namespace {

namespace ui = microide::workspace::ui;
using microide::render::TextRenderer;
using microide::render::Theme;
using microide::workspace::WorkspaceShell;

constexpr float kSheetWidth = 1000.0f;
constexpr float kSheetMargin = ui::kGapL;
constexpr float kCaptionHeight = ui::kRowHeight;
constexpr float kCellGap = ui::kGapL;
constexpr float kGlyphReach = 5.0f;

struct GalleryContext {
  SDL_Renderer* renderer = nullptr;
  const Theme& theme;
  const TextRenderer& text;
};

struct GalleryCell {
  std::string name;
  float width = 0.0f;
  float height = 0.0f;
  std::function<void(const GalleryContext&, const SDL_FRect&)> paint;
};

struct GallerySection {
  std::string title;
  SDL_Color Theme::*background = &Theme::surface_background;
  std::vector<GalleryCell> cells;
};

struct PlacedCell {
  const GallerySection* section = nullptr;
  const GalleryCell* cell = nullptr;
  SDL_FRect caption{};
  SDL_FRect rect{};
};

struct GalleryLayout {
  std::vector<std::pair<const GallerySection*, SDL_FRect>> titles;
  std::vector<PlacedCell> cells;
  float height = 0.0f;
};

GalleryLayout LayOutGallery(const std::vector<GallerySection>& sections) {
  GalleryLayout layout;
  float y = kSheetMargin;
  for (const GallerySection& section : sections) {
    layout.titles.emplace_back(&section,
                               SDL_FRect{kSheetMargin, y, kSheetWidth - 2.0f * kSheetMargin, ui::kHeaderHeight});
    y += ui::kHeaderHeight;
    float x = kSheetMargin;
    float line_height = 0.0f;
    for (const GalleryCell& cell : section.cells) {
      if (x > kSheetMargin && x + cell.width > kSheetWidth - kSheetMargin) {
        x = kSheetMargin;
        y += kCaptionHeight + line_height + kCellGap;
        line_height = 0.0f;
      }
      layout.cells.push_back(PlacedCell{.section = &section,
                                        .cell = &cell,
                                        .caption = SDL_FRect{x, y, cell.width, kCaptionHeight},
                                        .rect = SDL_FRect{x, y + kCaptionHeight, cell.width, cell.height}});
      x += cell.width + kCellGap;
      line_height = std::max(line_height, cell.height);
    }
    y += kCaptionHeight + line_height + kCellGap;
  }
  layout.height = y + kSheetMargin;
  return layout;
}

enum class GlyphBox {
  Reach,
  Button,
};

struct GlyphSpec {
  std::string primitive;
  std::string label;
  std::function<void(SDL_Renderer*, const SDL_FRect&, SDL_Color)> draw;
  GlyphBox box = GlyphBox::Reach;
};

std::vector<GlyphSpec> GlyphSpecs(const Theme& theme) {
  using namespace microide::workspace::detail;
  using Control = WorkspaceShell::WindowControlButtonId;
  const auto plain = [](void (*draw)(SDL_Renderer*, const SDL_FRect&, SDL_Color)) {
    return [draw](SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) { draw(renderer, rect, color); };
  };
  const auto chevron = [](GlyphDirection direction) {
    return [direction](SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
      DrawChevronGlyph(renderer, rect, direction, color);
    };
  };
  const auto window_control = [](Control id, bool expanded) {
    return [id, expanded](SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
      DrawWindowControlGlyph(renderer, rect, id, color, expanded);
    };
  };
  const SDL_Color hover = theme.text_primary;
  return {
      {"Close", "Close", plain(DrawCloseGlyph)},
      {"HoverableClose", "Close, hovered",
       [hover](SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
         DrawHoverableCloseGlyph(renderer, rect, true, color, hover);
       }},
      {"StripTabClose", "Tab close",
       [hover](SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
         const SDL_FRect close = workspace::MakeRect(rect.x + rect.w - 18.0f, rect.y + 2.0f, 18.0f, 18.0f);
         DrawStripTabCloseGlyph(renderer, rect, close, false, color, hover);
       }},
      {"Chevron", "Chevron up", chevron(GlyphDirection::Up)},
      {"Chevron", "Chevron down", chevron(GlyphDirection::Down)},
      {"Chevron", "Chevron left, back", chevron(GlyphDirection::Left)},
      {"Chevron", "Chevron right", chevron(GlyphDirection::Right)},
      {"Play", "Play", plain(DrawPlayGlyph)},
      {"Pause", "Pause", plain(DrawPauseGlyph)},
      {"Stop", "Stop", plain(DrawStopGlyph)},
      {"StepOver", "Step over", plain(DrawStepOverGlyph), GlyphBox::Button},
      {"StepInto", "Step into", plain(DrawStepIntoGlyph)},
      {"StepOut", "Step out", plain(DrawStepOutGlyph)},
      {"Restart", "Restart", plain(DrawRestartGlyph), GlyphBox::Button},
      {"ReverseContinue", "Reverse continue", plain(DrawReverseContinueGlyph)},
      {"StepBack", "Step back", plain(DrawStepBackGlyph), GlyphBox::Button},
      {"Check", "Check", plain(DrawCheckGlyph), GlyphBox::Button},
      {"Plus", "Plus", plain(DrawPlusGlyph)},
      {"Folder", "Folder", plain(DrawFolderGlyph)},
      {"Search", "Search", plain(DrawSearchGlyph)},
      {"Branch", "Branch", plain(DrawBranchGlyph), GlyphBox::Button},
      {"Prompt", "Prompt", plain(DrawPromptGlyph)},
      {"Ellipsis", "Ellipsis", plain(DrawEllipsisGlyph)},
      {"Outline", "Outline", plain(DrawOutlineGlyph)},
      {"Note", "Note", plain(DrawNoteGlyph)},
      {"List", "List, output channel", plain(DrawListGlyph)},
      {"ReadingView", "Reading view tab", plain(DrawReadingViewGlyph)},
      {"Problems", "Problems", plain(DrawProblemsGlyph)},
      {"Settings", "Settings", plain(DrawSettingsGlyph)},
      {"Watch", "Watch", plain(DrawWatchGlyph)},
      {"Breakpoint", "Breakpoint", plain(DrawBreakpointGlyph)},
      {"Collapse", "Collapse", plain(DrawCollapseGlyph)},
      {"Discard", "Discard", plain(DrawDiscardGlyph)},
      {"Comment", "Comment", plain(DrawCommentGlyph)},
      {"Sync", "Sync", plain(DrawSyncGlyph)},
      {"Bolt", "Bolt, code action", plain(render::DrawBoltGlyph)},
      {"Error", "Error", plain(DrawErrorGlyph)},
      {"DirtyDot", "Dirty dot", plain(DrawDirtyDotGlyph)},
      {"Clock", "Clock, note reminder", plain(DrawClockGlyph)},
      {"Host", "Host", plain(DrawHostGlyph)},
      {"InSelection", "In selection", plain(DrawInSelectionGlyph)},
      {"Replace", "Replace", plain(DrawReplaceGlyph)},
      {"ReplaceAll", "Replace all", plain(DrawReplaceAllGlyph)},
      {"Keyboard", "Keyboard", plain(DrawKeyboardGlyph), GlyphBox::Button},
      {"WindowControl", "Minimize", window_control(Control::Minimize, false), GlyphBox::Button},
      {"WindowControl", "Maximize", window_control(Control::Maximize, false), GlyphBox::Button},
      {"WindowControl", "Restore", window_control(Control::Maximize, true), GlyphBox::Button},
      {"WindowControl", "Close window", window_control(Control::Close, false), GlyphBox::Button},
      {"", "Chevron, folded",
       [](SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
         DrawChevron(renderer, rect.x + std::floor((rect.w - 8.0f) * 0.5f), rect.y + std::floor(rect.h * 0.5f), false,
                     color);
       }},
      {"", "Chevron, open",
       [](SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
         DrawChevron(renderer, rect.x + std::floor((rect.w - 8.0f) * 0.5f), rect.y + std::floor(rect.h * 0.5f), true,
                     color);
       }},
      {"", "Dot",
       [](SDL_Renderer* renderer, const SDL_FRect& rect, SDL_Color color) {
         DrawGlyphDot(renderer, rect.x + rect.w * 0.5f, rect.y + rect.h * 0.5f, color);
       }},
  };
}

std::set<std::string> GlyphPrimitivesInTheHeader() {
  std::set<std::string> names;
  const std::regex definition(R"(\ninline void Draw(\w+)Glyph\()");
  for (const char* header : {"src/workspace/render/WorkspaceShellRenderPrimitives.h", "src/render/GutterGlyphs.h"}) {
    const std::string text = ReadFile(architecture::RepoRoot() / header);
    for (std::sregex_iterator match(text.begin(), text.end(), definition), end; match != end; ++match) {
      names.insert((*match)[1].str());
    }
  }
  return names;
}

GalleryCell TextActionCell(std::string name, workspace::ToolbarItemKind kind, std::string_view label, bool enabled,
                           bool hovered, bool on) {
  return GalleryCell{
      .name = std::move(name),
      .width = 150.0f,
      .height = ui::kControlHeight,
      .paint = [kind, label, enabled, hovered, on](const GalleryContext& context, const SDL_FRect& cell) {
        const workspace::ToolbarItem item{.label = label, .label_width = context.text.MeasureWidth(label), .kind = kind};
        workspace::PaintToolbarButton(context.renderer,
                                      workspace::ToolbarButtonPaint{
                                          .rect = SDL_FRect{cell.x, cell.y,
                                                            std::min(cell.w, workspace::ToolbarItemWidth(item)), cell.h},
                                          .kind = kind,
                                          .label = label,
                                          .enabled = enabled,
                                          .hovered = hovered,
                                          .active = on},
                                      context.theme, context.text);
      }};
}

GallerySection TextActionSection() {
  using Kind = workspace::ToolbarItemKind;
  return GallerySection{.title = "Text actions: one filled primary per surface, plain text actions, toggles",
                        .cells = {
                            TextActionCell("primary", Kind::Primary, "Commit", true, false, false),
                            TextActionCell("primary, hover", Kind::Primary, "Commit", true, true, false),
                            TextActionCell("primary, disabled", Kind::Primary, "Commit", false, false, false),
                            TextActionCell("plain", Kind::Text, "Reload", true, false, false),
                            TextActionCell("plain, hover", Kind::Text, "Reload", true, true, false),
                            TextActionCell("plain, disabled", Kind::Text, "Reload", false, false, false),
                            TextActionCell("toggle, off", Kind::Toggle, "Word wrap", true, false, false),
                            TextActionCell("toggle, hover", Kind::Toggle, "Word wrap", true, true, false),
                            TextActionCell("toggle, on", Kind::Toggle, "Word wrap", true, false, true),
                            TextActionCell("toggle, disabled", Kind::Toggle, "Word wrap", false, false, false),
                        }};
}

GalleryCell PickOneCell(std::string name, bool chosen, bool hovered) {
  return GalleryCell{.name = std::move(name),
                     .width = 80.0f,
                     .height = ui::kControlHeight,
                     .paint = [chosen, hovered](const GalleryContext& context, const SDL_FRect& cell) {
                       const std::string_view label = "Project";
                       const SDL_FRect rect{cell.x, cell.y,
                                            std::min(cell.w, context.text.MeasureWidth(label) + 2.0f * ui::kGapL),
                                            cell.h};
                       workspace::detail::DrawPickOneSegment(
                           context.text, context.renderer, context.theme, rect, label,
                           workspace::detail::TextActionState{.hovered = hovered, .on = chosen});
                     }};
}

GallerySection PickOneSection() {
  return GallerySection{.title = "Pick-one segments: the chosen one carries the accent bar",
                        .cells = {
                            PickOneCell("segment", false, false),
                            PickOneCell("segment, hover", false, true),
                            PickOneCell("segment, chosen", true, false),
                        }};
}

GalleryCell StepperCell(std::string name, bool decrease_hovered, bool on_hovered_row) {
  return GalleryCell{.name = std::move(name),
                     .width = 2.0f * ui::kGlyphButtonWidth + 60.0f,
                     .height = ui::kControlHeight,
                     .paint = [decrease_hovered, on_hovered_row](const GalleryContext& context, const SDL_FRect& cell) {
                       const SDL_Color row = on_hovered_row ? context.theme.row_highlight
                                                            : context.theme.surface_background;
                       workspace::detail::FillRect(context.renderer, cell, row);
                       workspace::detail::DrawStepper(
                           context.text, context.renderer, context.theme,
                           workspace::detail::StepperPaint{
                               .decrease = SDL_FRect{cell.x, cell.y, ui::kGlyphButtonWidth, cell.h},
                               .value = SDL_FRect{cell.x + ui::kGlyphButtonWidth, cell.y,
                                                  cell.w - 2.0f * ui::kGlyphButtonWidth, cell.h},
                               .increase = SDL_FRect{cell.x + cell.w - ui::kGlyphButtonWidth, cell.y,
                                                     ui::kGlyphButtonWidth, cell.h},
                               .shown = "4",
                               .decrease_hovered = decrease_hovered},
                           row);
                     }};
}

GalleryCell ChoiceCell(std::string name, bool hovered, bool on_selected_row) {
  return GalleryCell{.name = std::move(name),
                     .width = 120.0f,
                     .height = ui::kControlHeight,
                     .paint = [hovered, on_selected_row](const GalleryContext& context, const SDL_FRect& cell) {
                       const SDL_Color row = on_selected_row ? context.theme.selection_strong
                                                             : context.theme.surface_background;
                       workspace::detail::FillRect(context.renderer, cell, row);
                       const std::string_view label = "compact";
                       const SDL_FRect rect{cell.x, cell.y,
                                            workspace::ChoiceWidth(context.text, label, cell.w), cell.h};
                       workspace::detail::DrawChoice(context.text, context.renderer, context.theme, rect, label,
                                                     hovered, row);
                     }};
}

GalleryCell OpenChoiceCell() {
  static constexpr workspace::MenuItemSpec kValues[] = {
      {.label = "regular", .checkable = true},
      {.label = "compact", .checkable = true},
  };
  float menu_height = 2.0f * workspace::kPopupInset;
  for (const workspace::MenuItemSpec& item : kValues) {
    menu_height += workspace::PopupRowHeight(item);
  }
  return GalleryCell{
      .name = "open",
      .width = 120.0f,
      .height = ui::kControlHeight + menu_height,
      .paint = [menu_height](const GalleryContext& context, const SDL_FRect& cell) {
        const std::string_view label = "compact";
        const SDL_FRect choice{cell.x, cell.y, workspace::ChoiceWidth(context.text, label, cell.w),
                               ui::kControlHeight};
        workspace::detail::FillRect(context.renderer, cell, context.theme.surface_background);
        workspace::detail::DrawChoice(context.text, context.renderer, context.theme, choice, label, true,
                                      context.theme.surface_background);
        const auto frame = std::make_unique<workspace::PreparedFrameState>();
        workspace::MenuPopupPaint& popup = frame->menu_popups[0];
        popup.visible = true;
        popup.rect = SDL_FRect{cell.x, cell.y + ui::kControlHeight, cell.w, menu_height};
        workspace::ForEachPopupRow(kValues, popup.rect, [&](std::size_t index, const SDL_FRect& rect) {
          workspace::MenuRowPaint row{.rect = rect, .enabled = true, .checked = index == 1, .hovered = index == 0};
          popup.SetLabel(row, kValues[index].label);
          popup.rows.push_back(row);
          return true;
        });
        workspace::PaintMenuPopups(context.renderer, *frame, context.theme, context.text);
      }};
}

GallerySection StepperAndChoiceSection() {
  return GallerySection{
      .title = "Steppers and choices: glyph-button chevrons, a hover fill above the row, no border",
      .cells = {
          StepperCell("stepper", false, false),
          StepperCell("hover", true, false),
          StepperCell("hover, row", true, true),
          ChoiceCell("choice", false, false),
          ChoiceCell("hover", true, false),
          ChoiceCell("hover, selected", true, true),
          OpenChoiceCell(),
      }};
}

GallerySection GlyphButtonSection() {
  using Glyph = workspace::ToolbarGlyph;
  const std::pair<Glyph, const char*> glyphs[] = {
      {Glyph::Back, "Back"},       {Glyph::ChevronUp, "Previous"}, {Glyph::ChevronDown, "Next"},
      {Glyph::Check, "Check"},     {Glyph::Collapse, "Collapse"},  {Glyph::Comment, "Comment"},
      {Glyph::Discard, "Discard"}, {Glyph::Ellipsis, "More"},      {Glyph::Plus, "Add"},
      {Glyph::Sync, "Sync"},
  };
  GallerySection section{.title = "Glyph buttons: default, hover, toggled, disabled",
                         .background = &Theme::chrome_background};
  for (const auto& [glyph, name] : glyphs) {
    section.cells.push_back(GalleryCell{
        .name = name,
        .width = 4.0f * ui::kGlyphButtonWidth + 3.0f * ui::kGapXs,
        .height = ui::kGlyphButtonHeight,
        .paint = [glyph](const GalleryContext& context, const SDL_FRect& cell) {
          const struct {
            bool enabled;
            bool hovered;
            bool active;
          } states[] = {{true, false, false}, {true, true, false}, {true, false, true}, {false, false, false}};
          float x = cell.x;
          for (const auto& state : states) {
            workspace::PaintToolbarButton(
                context.renderer,
                workspace::ToolbarButtonPaint{.rect = SDL_FRect{x, cell.y, ui::kGlyphButtonWidth, cell.h},
                                              .glyph = glyph,
                                              .kind = workspace::ToolbarItemKind::Glyph,
                                              .enabled = state.enabled,
                                              .hovered = state.hovered,
                                              .active = state.active},
                context.theme, context.text);
            x += ui::kGlyphButtonWidth + ui::kGapXs;
          }
        }});
  }
  return section;
}

SDL_FRect GlyphReachBox(const SDL_FRect& rect) {
  const float cx = std::floor(rect.x + rect.w * 0.5f);
  const float cy = std::floor(rect.y + rect.h * 0.5f);
  return SDL_FRect{cx - kGlyphReach, cy - kGlyphReach, 2.0f * kGlyphReach + 2.0f, 2.0f * kGlyphReach + 2.0f};
}

GallerySection GlyphSection(const Theme& theme) {
  GallerySection section{.title = "Glyphs: secondary ink, primary ink", .background = &Theme::chrome_background};
  for (GlyphSpec& glyph : GlyphSpecs(theme)) {
    section.cells.push_back(GalleryCell{
        .name = glyph.label,
        .width = 110.0f,
        .height = ui::kGlyphButtonHeight,
        .paint = [draw = std::move(glyph.draw), box = glyph.box](const GalleryContext& context,
                                                                 const SDL_FRect& cell) {
          float x = cell.x;
          for (const SDL_Color ink : {context.theme.text_secondary, context.theme.text_primary}) {
            const SDL_FRect button{x, cell.y, ui::kGlyphButtonWidth, cell.h};
            const render::PaintElement element(context.renderer,
                                               box == GlyphBox::Reach ? GlyphReachBox(button) : button,
                                               box == GlyphBox::Reach ? "glyph-reach" : "glyph-button");
            draw(context.renderer, button, ink);
            x += ui::kGlyphButtonWidth + ui::kGapS;
          }
        }});
  }
  return section;
}

GalleryCell ListCell() {
  constexpr float kWidth = 300.0f;
  struct Row {
    std::string_view label;
    std::string_view detail;
    int depth = 0;
    bool collapsible = false;
    bool collapsed = false;
    workspace::SidebarRowStatus status = workspace::SidebarRowStatus::None;
    bool dimmed = false;
    bool trailing = false;
    std::optional<workspace::SidebarRowMeter> meter;
  };
  static const std::vector<Row> rows = {
      {.label = "Section, open", .detail = "3", .collapsible = true, .trailing = true},
      {.label = "Row", .depth = 1},
      {.label = "Row with a detail", .detail = "src/workspace", .depth = 1},
      {.label = "Row under the pointer", .detail = "hover", .depth = 1},
      {.label = "Selected row", .detail = "selected", .depth = 1},
      {.label = "Dimmed row", .detail = "ignored", .depth = 1, .dimmed = true},
      {.label = "Working", .depth = 1, .status = workspace::SidebarRowStatus::Working},
      {.label = "Blocked", .depth = 1, .status = workspace::SidebarRowStatus::Blocked},
      {.label = "Done", .depth = 1, .status = workspace::SidebarRowStatus::Done},
      {.label = "Error", .depth = 1, .status = workspace::SidebarRowStatus::Error},
      {.label = "Idle", .depth = 1, .status = workspace::SidebarRowStatus::Idle},
      {.label = "Memory",
       .detail = "36.2 / 61.4 GB",
       .depth = 1,
       .trailing = true,
       .meter = workspace::SidebarRowMeter{.permille = 590}},
      {.label = "Section, folded", .detail = "12", .collapsible = true, .collapsed = true, .trailing = true},
      {.label = "A label far too long for the width of the list it is shown in", .detail = "detail", .depth = 1},
  };
  constexpr std::size_t kHovered = 3;
  constexpr std::size_t kSelected = 4;
  return GalleryCell{
      .name = "list rows and section headers",
      .width = kWidth,
      .height = static_cast<float>(rows.size()) * ui::kRowHeight,
      .paint = [](const GalleryContext& context, const SDL_FRect& cell) {
        workspace::ScrollableListLayout list;
        list.list_rect = cell;
        list.row_x = cell.x;
        list.row_y = cell.y;
        list.row_width = cell.w;
        list.row_step = ui::kRowHeight;
        list.row_height = ui::kRowHeight;
        list.visible_units = static_cast<float>(rows.size());
        list.visible_rows = static_cast<int>(rows.size());
        workspace::SidebarListInputs inputs;
        inputs.renderer = context.renderer;
        inputs.visible = true;
        inputs.sidebar = cell;
        inputs.list = list;
        inputs.row_count = rows.size();
        inputs.selected_index = kSelected;
        inputs.row_at = [](std::size_t i) {
          const Row& row = rows[i];
          return workspace::SidebarListRow{.primary = row.label,
                                           .secondary = row.detail,
                                           .depth = row.depth,
                                           .collapsible = row.collapsible,
                                           .collapsed = row.collapsed,
                                           .status = row.status,
                                           .dimmed = row.dimmed,
                                           .trailing = row.trailing,
                                           .meter = row.meter};
        };
        inputs.theme = &context.theme;
        inputs.text_renderer = &context.text;
        const float hovered_y = cell.y + (static_cast<float>(kHovered) + 0.5f) * ui::kRowHeight;
        inputs.pointer_over = [hovered_y](const SDL_FRect& rect) {
          return hovered_y >= rect.y && hovered_y < rect.y + rect.h;
        };
        inputs.damage = [](const SDL_FRect&) {};
        workspace::PreparedFrameState frame;
        workspace::PrepareSidebarListFrame(frame, inputs);
        workspace::PaintSidebarList(context.renderer, frame, context.theme, context.text);
      }};
}

workspace::SidebarRailLayout PaintGalleryRail(const GalleryContext& context, const SDL_FRect& cell,
                                              std::string_view active_view, const workspace::RailBadgeCounts& badges,
                                              std::size_t hovered_item) {
  static const std::vector<workspace::SidebarViewInfo> views = {
      {.id = "agents", .label = "Agents", .mode = workspace::SidebarMode::Agents},
      {.id = "tree", .label = "Files", .mode = workspace::SidebarMode::Tree},
      {.id = "search", .label = "Search", .mode = workspace::SidebarMode::Search},
      {.id = "git", .label = "Changes", .mode = workspace::SidebarMode::Git},
      {.id = "problems", .label = "Problems", .mode = workspace::SidebarMode::Problems},
      {.id = "tests", .label = "Tests", .mode = workspace::SidebarMode::Tests},
      {.id = "outline", .label = "Outline", .mode = workspace::SidebarMode::Outline},
      {.id = "notes", .label = "Notes", .mode = workspace::SidebarMode::Notes},
      {.id = "deploy", .label = "Deploy", .mode = workspace::SidebarMode::Plugin},
      {.id = "journal", .label = "Journal", .mode = workspace::SidebarMode::Plugin},
  };
  const SDL_FRect rail_rect{cell.x, cell.y, ui::kRailWidth, cell.h};
  const SDL_FRect panel{cell.x + ui::kRailWidth, cell.y, cell.w - ui::kRailWidth, cell.h};
  const workspace::SidebarRailLayout rail = workspace::ComputeSidebarRail(rail_rect, views, active_view, true);
  const workspace::SidebarViewInfo* active = nullptr;
  for (const workspace::SidebarViewInfo& view : views) {
    active = view.id == active_view ? &view : active;
  }
  const workspace::PanelHeader header = workspace::LayOutPanelHeader(
      active != nullptr ? active->mode : workspace::SidebarMode::Tree, panel, true, false, true);
  workspace::SidebarRailInputs inputs;
  inputs.renderer = context.renderer;
  inputs.visible = true;
  inputs.rail = &rail;
  inputs.header = &header;
  inputs.title_detail = "main";
  inputs.active_view_id = active_view;
  inputs.badges = badges;
  inputs.theme = &context.theme;
  inputs.text_renderer = &context.text;
  const SDL_FRect hovered = hovered_item < rail.items.size() ? rail.items[hovered_item].rect : SDL_FRect{};
  inputs.pointer_over = [hovered](const SDL_FRect& rect) {
    return hovered.w > 0.0f && rect.x == hovered.x && rect.y == hovered.y;
  };
  inputs.damage = [](const SDL_FRect&) {};
  workspace::PreparedFrameState frame;
  workspace::PrepareSidebarRailFrame(frame, inputs);
  render::FillRect(context.renderer, rail_rect, context.theme.chrome_background);
  workspace::PaintSidebarRail(context.renderer, frame, context.theme, context.text);
  return rail;
}

constexpr float kGalleryRailHeight = 11.0f * ui::kRailItemHeight;
constexpr float kGalleryRailPanelWidth = 220.0f;

GalleryCell RailCell(std::string name, std::string_view active_view, workspace::RailBadgeCounts badges,
                     std::size_t hovered_item) {
  return GalleryCell{
      .name = std::move(name),
      .width = ui::kRailWidth + kGalleryRailPanelWidth,
      .height = kGalleryRailHeight,
      .paint = [active_view, badges, hovered_item](const GalleryContext& context, const SDL_FRect& cell) {
        (void)PaintGalleryRail(context, cell, active_view, badges, hovered_item);
      }};
}

GalleryCell BannerCell(std::string name, workspace::EditorBannerState::Kind kind, std::string message,
                       std::optional<std::size_t> hovered_action, bool dismiss_hovered) {
  return GalleryCell{
      .name = std::move(name),
      .width = 640.0f,
      .height = ui::kHeaderHeight,
      .paint = [kind, message = std::move(message), hovered_action, dismiss_hovered](const GalleryContext& context,
                                                                                    const SDL_FRect& cell) {
        workspace::PreparedFrameState::EditorAreaChromePaint::Banner banner;
        banner.shown = true;
        banner.strip = cell;
        banner.message = message;
        banner.tone = workspace::EditorBannerTone(kind);
        banner.buttons = workspace::ComputeEditorBannerButtonRects(cell, workspace::EditorBannerButtonsFor(kind));
        if (hovered_action.has_value() && *hovered_action < banner.hovered.size()) {
          banner.hovered[*hovered_action] = true;
        }
        banner.dismiss_hovered = dismiss_hovered;
        workspace::PaintEditorBanner(context.renderer, banner, context.theme, context.text);
      }};
}

GalleryCell EmptyStateCell(std::string name, float width, bool with_action, bool hovered) {
  return GalleryCell{
      .name = std::move(name),
      .width = width,
      .height = ui::kControlHeight,
      .paint = [with_action, hovered](const GalleryContext& context, const SDL_FRect& cell) {
        workspace::EmptyStateRow row{.sentence = "No tests discovered.",
                                     .sentence_width = context.text.MeasureWidth("No tests discovered.")};
        if (with_action) {
          row.action = workspace::EmptyStateAction{.action = workspace::ActionId::ShowOutput,
                                                   .label = "Discover Tests",
                                                   .label_width = context.text.MeasureWidth("Discover Tests")};
        }
        workspace::PaintEmptyStateRow(context.renderer, context.theme, context.text,
                                      workspace::LayOutEmptyStateRow(cell, row), row, hovered,
                                      context.theme.surface_background);
      }};
}

GallerySection EmptyStateSection() {
  return GallerySection{.title = "Empty state row: a sentence in the secondary tone, at most one text action",
                        .cells = {
                            EmptyStateCell("sentence", 300.0f, false, false),
                            EmptyStateCell("with an action", 300.0f, true, false),
                            EmptyStateCell("action under the pointer", 300.0f, true, true),
                            EmptyStateCell("too narrow for the action", 150.0f, true, false),
                        }};
}

GallerySection BannerSection() {
  using Kind = workspace::EditorBannerState::Kind;
  return GallerySection{
      .title = "Banner: a tone by kind, plain text actions, a close glyph",
      .cells = {
          BannerCell("warning", Kind::ExternalChange, "main.cpp changed on disk.", std::nullopt, false),
          BannerCell("warning, an action under the pointer", Kind::ExternalChange, "main.cpp changed on disk.", 0,
                     false),
          BannerCell("error", Kind::OpenFailed, "Could not read main.cpp: permission denied.", std::nullopt, false),
          BannerCell("error, close under the pointer", Kind::OpenFailed,
                     "Could not read main.cpp: permission denied.", std::nullopt, true),
          BannerCell("warning, read-only", Kind::ReadOnly, "main.cpp is read-only.", std::nullopt, false),
          BannerCell("error, the host is down", Kind::HostDisconnected,
                     "dev@box is disconnected: Connection refused. Edits stay in the mirror.", std::nullopt, false),
          BannerCell("error, the server would not install", Kind::HostInstallFailed,
                     "dev@box: the server could not be installed.", 1, false),
      }};
}

GalleryCell HoverCardCell(std::string name, std::string markdown) {
  return GalleryCell{
      .name = std::move(name),
      .width = 460.0f,
      .height = 140.0f,
      .paint = [markdown = std::move(markdown)](const GalleryContext& context, const SDL_FRect& cell) {
        workspace::MarkdownRenderer renderer;
        workspace::HoverPresentation hover;
        workspace::PresentHover(renderer, markdown, "F12", hover);
        const workspace::HoverCardFonts fonts{.ui = context.text, .code = context.text};
        const SDL_FPoint size = workspace::MeasureMarkdownHoverCard(hover, fonts, cell.w);
        const SDL_FRect card{cell.x, cell.y, std::min(cell.w, std::ceil(size.x)), std::min(cell.h, std::ceil(size.y))};
        workspace::CardPaint paint;
        workspace::LayOutMarkdownHoverCard(hover, fonts, context.theme, card, paint);
        workspace::PaintCard(context.renderer, paint, card, context.theme, context.text, context.text);
      }};
}

GallerySection HoverCardSection() {
  return GallerySection{
      .title = "Editor popup: hover, the declaration first, prose, a dim footer",
      .cells = {
          HoverCardCell("a type from a header",
                        "### struct `Task`  \nprovided by `\"scheduler.hpp\"`  \n\n---\nA unit of work the "
                        "scheduler runs once.\n\n---\n```cpp\nstruct Task {}\n```"),
          HoverCardCell("a function with parameters",
                        "### function `printf`  \nprovided by `<cstdio>`  \n\n---\n\xe2\x86\x92 `int`  \n"
                        "Parameters:  \n- `const char *__restrict __format`\n\n---\n```cpp\nextern int "
                        "printf(const char *__restrict __format, ...)\n```"),
      }};
}

GalleryCell SignatureHelpCell(std::string name, workspace::SignatureHelpView view) {
  return GalleryCell{
      .name = std::move(name),
      .width = 460.0f,
      .height = 100.0f,
      .paint = [view = std::move(view)](const GalleryContext& context, const SDL_FRect& cell) {
        const workspace::HoverCardFonts fonts{.ui = context.text, .code = context.text};
        const SDL_FPoint size = workspace::MeasureSignatureHelpCard(view, fonts, cell.w);
        const SDL_FRect card{cell.x, cell.y, std::min(cell.w, std::ceil(size.x)), std::min(cell.h, std::ceil(size.y))};
        workspace::CardPaint paint;
        workspace::LayOutSignatureHelpCard(view, fonts, context.theme, card, paint);
        workspace::PaintCard(context.renderer, paint, card, context.theme, context.text, context.text);
      }};
}

workspace::SignatureHelpView SignatureView(std::string label, std::string_view active, std::string position,
                                           std::string documentation) {
  workspace::SignatureHelpView view{.label = std::move(label), .position = std::move(position),
                                    .documentation = std::move(documentation)};
  view.active_begin = view.label.find(active);
  view.active_end = view.active_begin + active.size();
  return view;
}

GallerySection SignatureHelpSection() {
  return GallerySection{
      .title = "Editor popup: signature help, the active parameter bold and underlined",
      .cells = {
          SignatureHelpCell("one signature", SignatureView("void add(std::string name, int priority, int cost)",
                                                           "int priority", "", "int priority \u2014 runs first when high")),
          SignatureHelpCell("the second of two, a long doc clamped to two lines",
                            SignatureView("int printf(const char *format, ...)", "const char *format", "2 of 2",
                                          "Writes the formatted text to standard output. Returns the number of "
                                          "characters written, or a negative value on an error. See also fprintf "
                                          "and snprintf.")),
      }};
}

GalleryCell PromptCell(std::string name, bool dirty, workspace::PreparedFrameState::PromptDialogPaint prompt) {
  return GalleryCell{.name = std::move(name),
                     .width = 480.0f,
                     .height = 236.0f,
                     .paint = [dirty, prompt = std::move(prompt)](const GalleryContext& context,
                                                                 const SDL_FRect& cell) {
                       if (dirty) {
                         workspace::PaintDirtyPromptDialog(context.renderer, cell, prompt, context.theme,
                                                           context.text);
                       } else {
                         workspace::PreparedFrameState::PromptDialogPaint placed = prompt;
                         if (placed.geometry.in_place) {
                           placed.geometry = workspace::InPlacePromptGeometry(
                               SDL_FRect{cell.x + 60.0f, cell.y + 20.0f, 32.0f, 18.0f}, context.text.LineHeight(),
                               context.text.MeasureWidth(placed.input_text), context.text.MeasureWidth(placed.detail),
                               cell);
                         } else {
                           placed.geometry =
                               workspace::CenteredPromptGeometry(cell, static_cast<int>(placed.button_count));
                         }
                         workspace::PaintPromptDialog(context.renderer, cell, placed, context.theme, context.text);
                       }
                     }};
}

GallerySection PromptSection() {
  using Prompt = workspace::PreparedFrameState::PromptDialogPaint;
  Prompt confirm;
  confirm.shown = true;
  confirm.title = "Delete File";
  confirm.message = "Delete notes.md? This cannot be undone from the editor.";
  confirm.detail = "docs/notes.md";
  confirm.button_count = 2;
  confirm.labels = {"Delete", "Cancel"};
  confirm.selected = 1;
  confirm.hovered[0] = true;

  Prompt input;
  input.shown = true;
  input.title = "Rename";
  input.message = "Enter the new name.";
  input.text_input = true;
  input.input_text = "WorkspaceShellRenderPrompts.cpp";
  input.button_count = 2;
  input.labels = {"Rename", "Cancel"};
  input.selected = 0;

  Prompt dirty;
  dirty.shown = true;
  dirty.title = "Unsaved Changes";
  dirty.message = "main.cpp has unsaved changes.";
  dirty.button_count = 3;
  dirty.labels = {"Save", "Discard", "Cancel"};
  dirty.selected = 0;
  dirty.hovered[2] = true;

  Prompt rename;
  rename.shown = true;
  rename.text_input = true;
  rename.input_text = "Job";
  rename.detail = "7 references \u00b7 2 files";
  rename.geometry.in_place = true;

  return GallerySection{.title = "Prompt: a confirmation, an input, unsaved changes, a rename in place",
                        .cells = {
                            PromptCell("confirmation", false, std::move(confirm)),
                            PromptCell("input", false, std::move(input)),
                            PromptCell("unsaved changes", true, std::move(dirty)),
                            PromptCell("rename in place, with its reach", false, std::move(rename)),
                        }};
}

GalleryCell ToastCell(std::string name, workspace::NotificationService::Request request) {
  constexpr float kWindowWidth = 1280.0f;
  return GalleryCell{
      .name = std::move(name),
      .width = 480.0f,
      .height = 76.0f,
      .paint = [request = std::move(request)](const GalleryContext& context, const SDL_FRect& cell) {
        workspace::NotificationService service;
        Expect(service.Show(request, 0), "the gallery's toast posts");
        const workspace::WorkspaceContext workspace_context;
        const auto frame = std::make_unique<workspace::PreparedFrameState>();
        frame->notification_toasts = workspace::RenderViewModelBuilder(workspace_context)
                                         .BuildNotifications(service,
                                                             SDL_FRect{cell.x + cell.w - kWindowWidth, 0.0f,
                                                                       kWindowWidth, cell.y + cell.h},
                                                             SDL_FRect{cell.x + cell.w - kWindowWidth,
                                                                       cell.y + cell.h, kWindowWidth, 0.0f},
                                                             context.text);
        workspace::PaintNotificationToasts(context.renderer, *frame, context.theme, context.text);
      }};
}

constexpr std::string_view kReadingViewSample =
    "# Reading view\n\nProse with **bold**, *italic*, `code` and a [link](https://example.com).\n\n"
    "## Lists\n\n- a bullet\n- [ ] an open task\n- [x] a done task\n\n1. ordered\n\n> a quote\n\n"
    "```cpp\nint answer = 42;\n```\n\n| left | right |\n|:--|--:|\n| a | ~~b~~ |\n\n---\n";

GalleryCell ReadingViewCell(std::string name, float width, float height, bool too_large, std::uint32_t hovered_link) {
  return GalleryCell{
      .name = std::move(name),
      .width = width,
      .height = height,
      .paint = [too_large, hovered_link](const GalleryContext& context, const SDL_FRect& cell) {
        float scale_x = 1.0f;
        float scale_y = 1.0f;
        SDL_GetRenderScale(context.renderer, &scale_x, &scale_y);
        workspace::MarkdownViewService service({});
        service.Open(1, "gallery.md", {});
        service.SyncHeadingFaces(context.text, context.renderer, scale_x, scale_y);
        const SDL_FRect content = workspace::MarkdownViewContentRect(cell);
        const workspace::MarkdownLayoutMetrics metrics =
            workspace::MarkdownViewMetrics(context.text, context.text, service, content.w);
        auto document = std::make_shared<workspace::MarkdownDocument>();
        workspace::MarkdownBlockParser().Parse(kReadingViewSample, *document);
        workspace::PreparedFrameState::MarkdownViewPaint view{
            .shown = true,
            .id = 1,
            .rect = cell,
            .content = content,
            .layout = too_large ? workspace::LayOutTooLargeMarkdown(metrics)
                                : workspace::LayOutMarkdown(std::move(document), metrics, {}),
            .hovered_link = hovered_link,
            .heading1 = service.HeadingFaces().level1.get(),
            .heading2 = service.HeadingFaces().level2.get(),
        };
        view.end_row = view.layout->FirstRowAtOrBelow(content.h);
        while (view.end_row < view.layout->rows.size() && view.layout->rows[view.end_row].y < content.h) {
          ++view.end_row;
        }
        std::array<workspace::PreparedFrameState::MarkdownViewPaint, workspace::kMaxEditorGroups> views{};
        views[0] = std::move(view);
        workspace::PaintMarkdownViews(context.renderer, views, context.theme, context.text, context.text);
      }};
}

GallerySection ReadingViewSection() {
  return GallerySection{.title = "Reading view: a Markdown document drawn, never edited",
                        .cells = {
                            ReadingViewCell("a document", 460.0f, 560.0f, false, 0),
                            ReadingViewCell("a hovered link", 460.0f, 140.0f, false, 1),
                            ReadingViewCell("over the size cap", 460.0f, 80.0f, true, 0),
                        }};
}

GallerySection ToastSection() {
  using Request = workspace::NotificationService::Request;
  using Action = workspace::NotificationService::Action;
  using Tone = workspace::NotificationService::Tone;
  return GallerySection{
      .title = "Toast: a tone, a message, plain text actions and never a filled one",
      .cells = {
          ToastCell("info", Request{.tone = Tone::Info, .key = "gallery.info", .message = "Copied the path"}),
          ToastCell("a failure: Details opens its output",
                    Request{.tone = Tone::Error,
                            .key = "gallery.error",
                            .message = "Push failed: no remote",
                            .sticky = true,
                            .actions = {Action{.label = "Add Remote…"}, Action{.label = "Details"}}}),
          ToastCell("a decision, three actions",
                    Request{.tone = Tone::Warning,
                            .key = "gallery.conflict",
                            .message = "notes.md changed on both sides",
                            .sticky = true,
                            .actions = {Action{.label = "Merge"}, Action{.label = "Keep Local"},
                                        Action{.label = "Take Remote"}}}),
          ToastCell("progress",
                    Request{.tone = Tone::Info,
                            .key = "gallery.progress",
                            .message = "Indexing the project",
                            .sticky = true,
                            .progress = 0.4f}),
      }};
}

GalleryCell MenuCell() {
  constexpr float kWidth = 260.0f;
  static constexpr workspace::MenuItemSpec kItems[] = {
      {.label = "Save", .accelerator = "Ctrl+S"},
      {.label = "Save All", .accelerator = "Ctrl+Shift+S"},
      {.separator = true},
      {.label = "Word Wrap", .checkable = true},
      {.label = "Revert File"},
  };
  float height = 2.0f * workspace::kPopupInset;
  for (const workspace::MenuItemSpec& item : kItems) {
    height += workspace::PopupRowHeight(item);
  }
  return GalleryCell{
      .name = "menu: a row under the pointer, a checked row, a disabled row",
      .width = kWidth,
      .height = height,
      .paint = [](const GalleryContext& context, const SDL_FRect& cell) {
        const auto frame = std::make_unique<workspace::PreparedFrameState>();
        workspace::MenuPopupPaint& popup = frame->menu_popups[0];
        popup.visible = true;
        popup.rect = cell;
        workspace::ForEachPopupRow(kItems, cell, [&](std::size_t index, const SDL_FRect& rect) {
          const workspace::MenuItemSpec& item = kItems[index];
          workspace::MenuRowPaint row{.rect = rect,
                                      .enabled = index != 4,
                                      .checked = item.checkable,
                                      .hovered = index == 1,
                                      .separator = item.separator};
          popup.SetLabel(row, item.label);
          popup.SetAccelerator(row, item.accelerator);
          popup.rows.push_back(row);
          return true;
        });
        workspace::PaintMenuPopups(context.renderer, *frame, context.theme, context.text);
      }};
}

GalleryCell StatusBarCell(std::string name, bool pointer_on_first_action) {
  return GalleryCell{
      .name = std::move(name),
      .width = kSheetWidth - 2.0f * kSheetMargin,
      .height = ui::kControlHeight,
      .paint = [pointer_on_first_action](const GalleryContext& context, const SDL_FRect& cell) {
        using Id = workspace::StatusBarSegmentId;
        using Glyph = workspace::StatusGlyph;
        const auto segment = [](Id id, bool clickable, std::initializer_list<workspace::StatusRunView> runs) {
          workspace::StatusBarSegmentViewModel value{.id = id, .clickable = clickable};
          for (const workspace::StatusRunView& run : runs) {
            value.runs.push_back(run);
          }
          return value;
        };
        const auto frame = std::make_unique<workspace::PreparedFrameState>();
        workspace::StatusBarViewModel& bar = frame->status_bar;
        bar.visible = true;
        bar.rect = cell;
        bar.left_segments.push_back(segment(Id::Remote, true, {{.glyph = Glyph::Host, .text = "build-box"}}));
        workspace::StatusBarSegmentViewModel branch =
            segment(Id::Branch, true, {{.glyph = Glyph::Branch, .text = "main"}});
        branch.dirty = true;
        bar.left_segments.push_back(branch);
        bar.right_segments.push_back(
            segment(Id::Problems, true,
                    {{.glyph = Glyph::Error, .tone = workspace::StatusTone::Error, .text = "2"},
                     {.glyph = Glyph::Warning, .tone = workspace::StatusTone::Warning, .text = "5"}}));
        bar.right_segments.push_back(segment(Id::LineColumn, false, {{.text = "Ln 12, Col 8"}}));
        bar.right_segments.push_back(segment(Id::Language, true, {{.text = "C++"}}));
        bar.right_segments.push_back(segment(Id::Indent, false, {{.text = "Spaces: 2"}}));
        bar.right_segments.push_back(segment(Id::Encoding, false, {{.text = "UTF-8"}}));
        bar.right_segments.push_back(segment(Id::LineEnding, false, {{.text = "LF"}}));
        workspace::StatusBarSegmentViewModel lsp = segment(Id::Lsp, true, {{.text = "clangd: indexing"}});
        lsp.tone = workspace::StatusTone::Warning;
        bar.right_segments.push_back(lsp);
        bool pointer_free = pointer_on_first_action;
        workspace::SettleStatusBarSegments(*frame, context.theme, context.text, [&](const SDL_FRect&) {
          return std::exchange(pointer_free, false);
        });
        workspace::PaintStatusBar(context.renderer, *frame, context.theme, context.text);
      }};
}

GalleryCell StripTabCell() {
  return GalleryCell{
      .name = "panel strip: active, at rest, under the pointer, wants attention, a failed exit, then the output "
              "channels and the hidden-tabs button",
      .width = kSheetWidth - 2.0f * kSheetMargin,
      .height = ui::kHeaderHeight,
      .paint = [](const GalleryContext& context, const SDL_FRect& cell) {
        workspace::WorkspaceLayout layout;
        layout.bottom_panel = cell;
        const float right = cell.x + cell.w - ui::kGapM;
        const SDL_FRect maximize{right - ui::kGlyphButtonWidth,
                                 cell.y + (cell.h - ui::kGlyphButtonHeight) * 0.5f, ui::kGlyphButtonWidth,
                                 ui::kGlyphButtonHeight};
        const SDL_FRect new_terminal{maximize.x - ui::kGlyphButtonWidth, maximize.y, maximize.w, maximize.h};
        const SDL_FRect hidden{new_terminal.x - 2.0f * ui::kGlyphButtonWidth, maximize.y,
                               2.0f * ui::kGlyphButtonWidth, maximize.h};

        std::vector<workspace::VisibleStripTab> tabs;
        float x = cell.x;
        std::size_t under_pointer = 0;
        const auto add = [&](std::string_view title, bool attention = false,
                             int failed_exit_code = 0) -> workspace::VisibleStripTab& {
          workspace::VisibleStripTab& tab = tabs.emplace_back();
          tab.index = tabs.size() - 1;
          tab.display_title = title;
          tab.attention = attention;
          tab.failed_exit_code = failed_exit_code;
          workspace::ExitCodeTextBuffer buffer;
          const float code_width =
              failed_exit_code > 0 ? context.text.MeasureWidth(workspace::ExitCodeText(failed_exit_code, buffer)) : 0.0f;
          const float lead = tab.index >= 5 ? workspace::kStripTabLeadingGlyphAdvance : 0.0f;
          const float width = workspace::kPanelTabTextInset + lead + context.text.MeasureWidth(title) +
                              workspace::kPanelTabCloseReserve + workspace::StripTabMarksWidth(attention, code_width);
          tab.rect = SDL_FRect{x, cell.y, width, cell.h};
          tab.close_rect = SDL_FRect{
              x + width - workspace::kWorkspaceTabCloseButtonRightInset - workspace::kWorkspaceTabCloseButtonSize,
              cell.y + (cell.h - workspace::kWorkspaceTabCloseButtonSize) * 0.5f,
              workspace::kWorkspaceTabCloseButtonSize, workspace::kWorkspaceTabCloseButtonSize};
          x += width;
          return tab;
        };
        add("microide").active = true;
        add("build");
        add("tests");
        under_pointer = tabs.back().index;
        add("server", true);
        add("deploy", false, 2);
        x += workspace::kStripGroupDividerCell;
        workspace::VisibleStripTab& git = add("Git");
        git.leading_glyph = microide::workspace::StripTabGlyph::List;
        git.group_divider = SDL_FRect{git.rect.x - workspace::kStripGroupDividerCell, cell.y,
                                      workspace::kStripGroupDividerCell, cell.h};
        add("clangd").leading_glyph = microide::workspace::StripTabGlyph::List;

        workspace::BottomPanelSurfaceViewModel panel;
        panel.content = workspace::PanelContentKind::Terminal;
        panel.tabs = &tabs;
        panel.tab_overflow = workspace::TabStripOverflowControls{.button = hidden, .hidden_right = 3};
        const SDL_FRect pointer_tab = tabs[under_pointer].rect;
        const auto frame = std::make_unique<workspace::PreparedFrameState>();
        workspace::PrepareBottomPanelHeaderFrame(
            *frame, workspace::BottomPanelHeaderInputs{
                        .renderer = context.renderer,
                        .layout = &layout,
                        .panel = &panel,
                        .theme = &context.theme,
                        .new_terminal_rect = new_terminal,
                        .maximize_rect = maximize,
                        .text = &context.text,
                        .pointer_over =
                            [pointer_tab](const SDL_FRect& rect) {
                              return rect.x == pointer_tab.x && rect.w == pointer_tab.w;
                            },
                        .damage = [](const SDL_FRect&) {}});
        workspace::PaintBottomPanelHeader(context.renderer, *frame, context.theme, context.text);
      }};
}

struct PickerRowFixture {
  std::string_view kind;
  std::string_view label;
  std::size_t match_start = 0;
  std::size_t match_length = 0;
  std::string_view detail;
  std::string_view secondary;
};

void FillOverlayRows(workspace::OverlaySurfaceViewModel& overlay, std::span<const PickerRowFixture> rows,
                     const TextRenderer& text) {
  overlay.total_rows = rows.size();
  overlay.list_layout = workspace::LayoutOverlayList(overlay.mode, overlay.overlay_rect, rows.size(), 0);
  overlay.match_spans.reserve(rows.size());
  for (const PickerRowFixture& row : rows) {
    workspace::OverlayListRowViewModel& shown = overlay.rows.emplace_back();
    shown.kind = row.kind;
    shown.primary = row.label;
    if (row.match_length > 0) {
      overlay.match_spans.push_back(workspace::OverlayMatchSpan{
          .start = static_cast<std::uint32_t>(row.match_start),
          .length = static_cast<std::uint32_t>(row.match_length),
          .x = text.MeasureWidth(row.label.substr(0, row.match_start)),
          .width = text.MeasureWidth(row.label.substr(row.match_start, row.match_length))});
      shown.matches = std::span<const workspace::OverlayMatchSpan>(&overlay.match_spans.back(), 1);
    }
    shown.detail = row.detail;
    shown.detail_offset = text.MeasureWidth(row.label) + ui::kGapL;
    shown.secondary = row.secondary;
    shown.secondary_width = row.secondary.empty() ? 0.0f : text.MeasureWidth(row.secondary) + 12.0f;
  }
}

GalleryCell PickerCell(std::string name, workspace::OverlayMode mode, std::string_view query,
                       std::string_view placeholder, std::string_view count,
                       std::vector<PickerRowFixture> rows) {
  constexpr float kWidth = ui::kPickerMinWidth + 2.0f * workspace::kPickerTopMargin;
  const SDL_FRect card = workspace::PickerCardRect(SDL_FRect{0.0f, 0.0f, kWidth, 4096.0f}, rows.size());
  return GalleryCell{
      .name = std::move(name),
      .width = kWidth,
      .height = card.h + 2.0f * workspace::kPickerTopMargin,
      .paint = [mode, query, placeholder, count, rows = std::move(rows)](const GalleryContext& context,
                                                                        const SDL_FRect& cell) {
        workspace::OverlaySurfaceViewModel overlay;
        overlay.visible = true;
        overlay.mode = mode;
        overlay.overlay_rect = workspace::PickerCardRect(cell, rows.size());
        const workspace::PickerLayout picker =
            workspace::LayoutPicker(overlay.overlay_rect, context.text.MeasureWidth(count));
        overlay.has_query_field = true;
        overlay.query_surface = workspace::TextInputSurface::FileFinder;
        overlay.current_surface = workspace::TextInputSurface::FileFinder;
        overlay.query_field = picker.input;
        overlay.query_display_text = query;
        overlay.query_placeholder = placeholder;
        overlay.query_placeholder_offset = context.text.MeasureWidth(query);
        overlay.count_rect = picker.count;
        overlay.count_text = count;
        FillOverlayRows(overlay, rows, context.text);
        workspace::PreparedFrameState::OverlayPointerPaint pointer;
        pointer.hovered_row = 2;
        workspace::PaintOverlaySurface(context.renderer, cell, overlay, pointer, context.theme, context.text);
      }};
}

GalleryCell CompletionCell() {
  static constexpr PickerRowFixture kRows[] = {
      {.kind = "m", .label = "RenderFrame", .match_length = 3, .secondary = "void"},
      {.kind = "f", .label = "RequestFrame", .match_length = 2, .secondary = "void"},
      {.kind = "v", .label = "redraw_pending", .match_length = 2, .secondary = "bool"},
      {.kind = "·", .label = "return", .match_length = 2},
  };
  constexpr float kColumn = 8.0f;
  const SDL_FRect bounds{0.0f, 0.0f, 1000.0f, 1000.0f};
  const SDL_FRect card = workspace::CaretListPopupRect(
      SDL_FRect{}, std::size(kRows), workspace::OverlayListStartOffset(workspace::OverlayMode::Completion),
      workspace::OverlayListFooterHeight(workspace::OverlayMode::Completion), kColumn, bounds);
  return GalleryCell{
      .name = "completion: the kind letter, the matched characters, the detail, the footer",
      .width = card.w,
      .height = card.h,
      .paint = [](const GalleryContext& context, const SDL_FRect& cell) {
        workspace::OverlaySurfaceViewModel overlay;
        overlay.visible = true;
        overlay.mode = workspace::OverlayMode::Completion;
        overlay.caret_anchored = true;
        overlay.overlay_rect = cell;
        overlay.kind_width = context.text.MeasureWidth("m") + ui::kGapM;
        overlay.footer_rect = workspace::OverlayListFooterRect(overlay.mode, cell);
        overlay.footer = "void RenderFrame(SDL_Renderer*)  Paints one frame.";
        FillOverlayRows(overlay, kRows, context.text);
        workspace::PaintOverlaySurface(context.renderer, cell, overlay, {}, context.theme, context.text);
      }};
}

GalleryCell FindWidgetCell(std::string name, workspace::FindWidgetKind kind, bool replace_mode, bool has_matches,
                           std::string_view count) {
  constexpr float kWidth = 484.0f;
  const SDL_FRect widget = workspace::ComputeFindWidgetRect(SDL_FRect{0.0f, 0.0f, kWidth, 200.0f}, replace_mode);
  return GalleryCell{
      .name = std::move(name),
      .width = kWidth,
      .height = widget.y + widget.h + widget.y,
      .paint = [kind, replace_mode, has_matches, count](const GalleryContext& context, const SDL_FRect& cell) {
        workspace::OverlayFindWidgetViewModel find;
        find.fw = workspace::ComputeFindWidgetLayout(cell, kind, replace_mode);
        find.replace_mode = find.fw.replace_mode;
        find.search_focused = true;
        find.toggles[0] = {.label = "Aa", .active = true};
        find.toggles[1] = {.label = kind == workspace::FindWidgetKind::Buffer ? "ab" : ".*"};
        find.toggles[2] = {.label = ".*"};
        find.has_query = true;
        find.has_matches = has_matches;
        find.search_display_text = "frame";
        find.replace_display_text = "snapshot";
        find.count_text = count;
        workspace::PreparedFrameState::FindWidgetPointerPaint pointer;
        pointer.next_hovered = true;
        workspace::PaintFindWidget(context.renderer, find, pointer, context.theme, context.text);
      }};
}

GallerySection PickerSection() {
  return GallerySection{
      .title = "Picker, completion and the find widget",
      .cells = {
          PickerCell("file finder: the matched characters, the folder, the selected row, a row under the pointer",
                     workspace::OverlayMode::FileFinder, "shell", {}, "3 of 3",
                     {{.label = "WorkspaceShell.cpp", .match_start = 9, .match_length = 5,
                       .detail = "src/workspace/shell"},
                      {.label = "WorkspaceShell.h", .match_start = 9, .match_length = 5,
                       .detail = "src/workspace/shell"},
                      {.label = "ShellEnvironment.cpp", .match_length = 5, .detail = "src/platform"}}),
          PickerCell("command palette: an empty query says its mode, a row shows its key",
                     workspace::OverlayMode::CommandPalette, ">", "Run a command", {},
                     {{.label = "File: Save", .secondary = "Ctrl+S"},
                      {.label = "Git: Add Remote…"},
                      {.label = "View: Toggle Terminal", .secondary = "Ctrl+`"}}),
          CompletionCell(),
          FindWidgetCell("find: toggles in the field, N of M", workspace::FindWidgetKind::Buffer, false, true,
                         "2 of 14"),
          FindWidgetCell("find and replace: no results", workspace::FindWidgetKind::Buffer, true, false,
                         "No results"),
          FindWidgetCell("terminal find: no disclosure, two toggles", workspace::FindWidgetKind::Terminal, false,
                         true, "1 of 3"),
      }};
}

std::vector<GallerySection> GallerySections(const Theme& theme) {
  std::vector<GallerySection> sections;
  sections.push_back(TextActionSection());
  sections.push_back(PickOneSection());
  sections.push_back(StepperAndChoiceSection());
  sections.push_back(GlyphButtonSection());
  sections.push_back(GlyphSection(theme));
  sections.push_back(GallerySection{
      .title = "List rows, section headers, and the rail with its badges",
      .cells = {
          ListCell(),
          RailCell("rail: Files active, Changes under the pointer", "tree",
                   workspace::RailBadgeCounts{.changes = 2, .errors = 62, .failed_tests = 100, .needs_you = 1}, 2),
          RailCell("rail: a plugin view active, conflicts", "deploy",
                   workspace::RailBadgeCounts{.changes = 128, .conflicts = true, .errors = 12}, 0),
      }});
  sections.push_back(EmptyStateSection());
  sections.push_back(BannerSection());
  sections.push_back(HoverCardSection());
  sections.push_back(SignatureHelpSection());
  sections.push_back(PromptSection());
  sections.push_back(ToastSection());
  sections.push_back(ReadingViewSection());
  sections.push_back(GallerySection{
      .title = "Menu, status segments and strip tabs",
      .cells = {
          MenuCell(),
          StatusBarCell("status bar: the host and the branch on the left, the file's facts on the right", false),
          StatusBarCell("status bar: an action under the pointer", true),
          StripTabCell(),
      }});
  sections.push_back(PickerSection());
  return sections;
}

bool HasInk(SDL_Surface* surface, const SDL_FRect& logical, float scale, SDL_Color background) {
  const SDL_PixelFormatDetails* format = SDL_GetPixelFormatDetails(surface->format);
  const int left = std::max(0, static_cast<int>(std::floor(logical.x * scale)));
  const int top = std::max(0, static_cast<int>(std::floor(logical.y * scale)));
  const int right = std::min(surface->w, static_cast<int>(std::ceil((logical.x + logical.w) * scale)));
  const int bottom = std::min(surface->h, static_cast<int>(std::ceil((logical.y + logical.h) * scale)));
  for (int y = top; y < bottom; ++y) {
    for (int x = left; x < right; ++x) {
      Uint8 r = 0;
      Uint8 g = 0;
      Uint8 b = 0;
      const Uint32 pixel =
          *reinterpret_cast<const Uint32*>(static_cast<const Uint8*>(surface->pixels) + y * surface->pitch + x * 4);
      SDL_GetRGB(pixel, format, nullptr, &r, &g, &b);
      if (r != background.r || g != background.g || b != background.b) {
        return true;
      }
    }
  }
  return false;
}

std::string DescribeRect(const SDL_FRect& rect) {
  const auto tenths = [](float value) {
    const long scaled = std::lround(value * 10.0f);
    return std::to_string(scaled / 10) + "." + std::to_string(std::labs(scaled % 10));
  };
  return tenths(rect.x) + "," + tenths(rect.y) + " " + tenths(rect.w) + "x" + tenths(rect.h);
}

std::string ScaleName(float scale) {
  const int tenths = static_cast<int>(std::lround(scale * 10.0f));
  return std::to_string(tenths / 10) + "." + std::to_string(tenths % 10) + "x";
}

void SaveContactSheet(SDL_Surface* surface, float scale) {
  const char* directory = std::getenv("MICROIDE_LOG_DIR");
  if (directory == nullptr || *directory == '\0') {
    return;
  }
  std::error_code ignored;
  std::filesystem::create_directories(directory, ignored);
  const std::filesystem::path path =
      std::filesystem::path(directory) / ("microide-gallery-" + ScaleName(scale) + ".bmp");
  SDL_Surface* opaque = SDL_ConvertSurface(surface, SDL_PIXELFORMAT_RGB24);
  Expect(opaque != nullptr, "the gallery should convert its sheet for saving");
  const bool saved = SDL_SaveBMP(opaque, path.string().c_str());
  SDL_DestroySurface(opaque);
  Expect(saved, "the gallery should write its contact sheet to " + path.string());
}

std::string RenderGalleryAt(float scale) {
  const Theme theme = render::MakeDefaultTheme();
  const std::vector<GallerySection> sections = GallerySections(theme);
  const GalleryLayout layout = LayOutGallery(sections);
  SoftwareCanvas canvas(static_cast<int>(std::ceil(kSheetWidth * scale)),
                        static_cast<int>(std::ceil(layout.height * scale)));
  Expect(SDL_SetRenderScale(canvas.renderer(), scale, scale), "the gallery should set its scale");
  TextRenderer text;
  text.EnsureInitialized(canvas.renderer(), scale, scale);
  const GalleryContext context{.renderer = canvas.renderer(), .theme = theme, .text = text};
  using namespace microide::workspace::detail;

  render::FillRect(canvas.renderer(), SDL_FRect{0.0f, 0.0f, kSheetWidth, layout.height}, theme.surface_background);
  for (const auto& [section, rect] : layout.titles) {
    const render::PaintElement element(canvas.renderer(), rect, "gallery-title");
    DrawVCenteredTextOn(text, canvas.renderer(), rect, 0.0f, theme.text_primary, theme.surface_background,
                        text.TruncateToWidthEphemeralView(section->title, rect.w));
  }
  (void)render::TakePaintOverruns();

  std::string failures;
  for (const PlacedCell& placed : layout.cells) {
    const SDL_Color background = theme.*(placed.section->background);
    {
      const render::PaintElement element(canvas.renderer(), placed.caption, "gallery-caption");
      DrawVCenteredTextOn(text, canvas.renderer(), placed.caption, 0.0f, theme.text_muted, theme.surface_background,
                          text.TruncateToWidthEphemeralView(placed.cell->name, placed.caption.w));
    }
    (void)render::TakePaintOverruns();
    {
      const render::PaintElement element(canvas.renderer(), placed.rect, "gallery-cell");
      render::FillRect(canvas.renderer(), placed.rect, background);
      placed.cell->paint(context, placed.rect);
    }
    const std::string which = " [" + placed.cell->name + " at " + ScaleName(scale);
    for (const render::PaintOverrun& overrun : render::TakePaintOverruns()) {
      failures += which + ": drew " + DescribeRect(overrun.draw_logical) + " outside " + overrun.element + " " +
                  DescribeRect(overrun.element_logical) + "]";
    }
    SDL_FlushRenderer(canvas.renderer());
    if (!HasInk(canvas.surface(), placed.rect, scale, background)) {
      failures += which + ": drew nothing]";
    }
  }
  SDL_FlushRenderer(canvas.renderer());
  SaveContactSheet(canvas.surface(), scale);
  return failures;
}

void TestGalleryRendersEveryComponentInsideItsElement() {
  EnsureDummySdlVideoInitialized();
  const bool was = render::PaintOverrunRecordingEnabled();
  render::SetPaintOverrunRecording(true);
  (void)render::TakePaintOverruns();
  std::string failures;
  for (const float scale : {1.0f, 1.5f, 2.0f}) {
    failures += RenderGalleryAt(scale);
  }
  render::SetPaintOverrunRecording(was);
  Expect(failures.empty(), "a gallery component drew outside its element, or drew nothing:" + failures);
}

struct RailDraws {
  std::vector<workspace::RailItem> items;
  std::vector<render::RecordedDraw> draws;
};

RailDraws RecordGalleryRail(const workspace::RailBadgeCounts& badges, float scale) {
  const Theme theme = render::MakeDefaultTheme();
  const SDL_FRect cell{0.0f, 0.0f, ui::kRailWidth + kGalleryRailPanelWidth, kGalleryRailHeight};
  SoftwareCanvas canvas(static_cast<int>(std::ceil(cell.w * scale)), static_cast<int>(std::ceil(cell.h * scale)));
  Expect(SDL_SetRenderScale(canvas.renderer(), scale, scale), "the rail canvas should take its scale");
  TextRenderer text;
  text.EnsureInitialized(canvas.renderer(), scale, scale);
  const GalleryContext context{.renderer = canvas.renderer(), .theme = theme, .text = text};
  RailDraws recorded;
  {
    const render::DrawRecorder recorder(recorded.draws, true);
    const workspace::SidebarRailLayout rail = PaintGalleryRail(context, cell, "tree", badges, 99);
    recorded.items.assign(rail.items.begin(), rail.items.end());
  }
  return recorded;
}

bool Within(const SDL_FRect& inner, const SDL_FRect& outer) {
  constexpr float kEdge = 1.0f / 64.0f;
  return inner.x >= outer.x - kEdge && inner.y >= outer.y - kEdge && inner.x + inner.w <= outer.x + outer.w + kEdge &&
         inner.y + inner.h <= outer.y + outer.h + kEdge;
}

bool Overlaps(const SDL_FRect& a, const SDL_FRect& b) {
  return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;
}

std::vector<SDL_FRect> InkOf(const RailDraws& recorded, const SDL_FRect& item) {
  std::vector<SDL_FRect> ink;
  for (const render::RecordedDraw& draw : recorded.draws) {
    const bool spans_the_item = draw.extent.h >= item.h - 0.5f;
    if (Within(draw.extent, item) && !spans_the_item) {
      ink.push_back(draw.extent);
    }
  }
  return ink;
}

workspace::SidebarRailItemPaint PaintOf(const workspace::RailItem& item) {
  return workspace::SidebarRailItemPaint{.rect = item.rect, .kind = item.kind, .mode = item.mode};
}

std::string DescribeScale(float scale) { return "at scale " + std::to_string(static_cast<int>(scale)); }

void TestEveryRailGlyphDeclaresItsFirstInkedRow() {
#if !MICROIDE_HAS_SDL3_TTF
  return;
#endif
  EnsureDummySdlVideoInitialized();
  for (const float scale : {1.0f, 2.0f}) {
    const RailDraws recorded = RecordGalleryRail({}, scale);
    Expect(recorded.items.size() >= 10, "the fixture rail shows its places, a plugin, the overflow, the dock and "
                                        "Settings " + DescribeScale(scale));
    for (const workspace::RailItem& item : recorded.items) {
      const std::vector<SDL_FRect> ink = InkOf(recorded, item.rect);
      float first = item.rect.y + item.rect.h;
      for (const SDL_FRect& rect : ink) {
        first = std::min(first, rect.y);
      }
      const float declared = workspace::RailItemInkTop(PaintOf(item));
      Expect(!ink.empty() && std::fabs(declared - first) < 1.0f / 64.0f,
             "rail item " + std::string(item.label) + " declares its glyph's first inked row " + DescribeScale(scale) +
                 ": declared " + std::to_string(declared - item.rect.y) + ", drawn " +
                 std::to_string(first - item.rect.y) + " below the item's top");
    }
  }
}

void TestARailBadgeNeverCoversItsGlyph() {
#if !MICROIDE_HAS_SDL3_TTF
  return;
#endif
  EnsureDummySdlVideoInitialized();
  constexpr float kClearance = 1.0f;
  constexpr float kMostHeight = 12.0f;
  const std::vector<std::pair<std::size_t, std::string>> counts = {{1, "1"}, {62, "62"}, {100, "99+"}};
  for (const float scale : {1.0f, 2.0f}) {
    const RailDraws plain = RecordGalleryRail({}, scale);
    for (const auto& [count, shown] : counts) {
      const RailDraws badged = RecordGalleryRail(
          {.changes = count, .errors = count, .failed_tests = count, .needs_you = count}, scale);
      std::size_t badge_items = 0;
      for (const workspace::RailItem& item : badged.items) {
        std::vector<render::RecordedDraw> badge;
        for (const render::RecordedDraw& draw : badged.draws) {
          const bool in_plain = std::any_of(plain.draws.begin(), plain.draws.end(),
                                            [&](const render::RecordedDraw& seen) { return seen.hash == draw.hash; });
          if (!in_plain && Within(draw.extent, item.rect)) {
            badge.push_back(draw);
          }
        }
        if (badge.empty()) {
          continue;
        }
        ++badge_items;
        const std::string what = "the " + shown + " badge on " + std::string(item.label) + " " + DescribeScale(scale);
        const auto fill = std::find_if(badge.begin(), badge.end(),
                                       [](const render::RecordedDraw& draw) { return draw.what.starts_with("fill"); });
        const auto digits = std::find_if(badge.begin(), badge.end(), [&](const render::RecordedDraw& draw) {
          return draw.what.starts_with(shown + " at ");
        });
        Expect(badge.size() == 2 && fill != badge.end() && digits != badge.end(),
               what + " is one fill and its whole count, " + std::to_string(badge.size()) + " draws");
        if (fill == badge.end() || digits == badge.end()) {
          continue;
        }
        const SDL_FRect& at = fill->extent;
        float ink_top = item.rect.y + item.rect.h;
        for (const SDL_FRect& rect : InkOf(plain, item.rect)) {
          ink_top = std::min(ink_top, rect.y);
          Expect(!Overlaps(at, rect) && !Overlaps(digits->extent, rect),
                 what + " leaves the glyph's ink whole: badge " + DescribeRect(at) + ", ink " + DescribeRect(rect));
        }
        Expect(at.y + at.h <= ink_top - kClearance + 1.0f / 64.0f,
               what + " ends a pixel above the glyph's first inked row: badge " + DescribeRect(at) +
                   ", ink from y=" + std::to_string(ink_top));
        Expect(at.y >= item.rect.y + kClearance - 1.0f / 64.0f && at.h <= kMostHeight,
               what + " starts a pixel below the item's top and is at most 12 px tall: " + DescribeRect(at));
        Expect(std::fabs(at.x + at.w - (item.rect.x + item.rect.w - ui::kAccentBar)) < 1.0f / 64.0f,
               what + " sits against the accent bar");
        Expect(Within(digits->extent, at), what + "'s count stays inside its fill: " + DescribeRect(digits->extent));
      }
      Expect(badge_items == 4, "Changes, Problems, Tests and the dock carry the " + shown + " badge " +
                                   DescribeScale(scale) + ", " + std::to_string(badge_items) + " did");
    }
  }
}

void TestABadgesCountFitsItsFillAndSitsInItsMiddle() {
#if !MICROIDE_HAS_SDL3_TTF
  return;
#endif
  EnsureDummySdlVideoInitialized();
  for (const float scale : {1.0f, 2.0f}) {
    const SDL_FRect cell{0.0f, 0.0f, ui::kRailWidth, 2.0f * ui::kRailItemHeight};
    SoftwareCanvas canvas(static_cast<int>(cell.w * scale), static_cast<int>(cell.h * scale));
    Expect(SDL_SetRenderScale(canvas.renderer(), scale, scale), "the canvas should take its scale");
    TextRenderer text;
    text.EnsureInitialized(canvas.renderer(), scale, scale);
    const workspace::SidebarRailItemPaint changes{.rect = SDL_FRect{0.0f, ui::kRailItemHeight, ui::kRailWidth,
                                                                     ui::kRailItemHeight},
                                                  .kind = workspace::RailItemKind::Place,
                                                  .mode = workspace::SidebarMode::Git};
    const SDL_FRect fill = workspace::RailBadgeFill(changes, text.MeasureWidth("99+"));
    const render::TextInkBand ink = text.CountInk();
    Expect(fill.h >= ink.height + 1.0f, "the Changes badge leaves its count a pixel to spare " + DescribeScale(scale) +
                                            ": fill " + std::to_string(fill.h) + ", count ink " +
                                            std::to_string(ink.height));
    const SDL_Color background{0, 0, 0, 255};
    render::FillRect(canvas.renderer(), cell, background);
    text.DrawCountInBand(canvas.renderer(), fill.x, fill, SDL_Color{255, 255, 255, 255}, "0123456789+");
    SDL_FlushRenderer(canvas.renderer());
    int first = -1;
    int last = -1;
    for (int y = 0; y < static_cast<int>(cell.h * scale); ++y) {
      for (int x = 0; x < static_cast<int>(cell.w * scale); ++x) {
        if (canvas.PixelAt(x, y).r > 0) {
          first = first < 0 ? y : first;
          last = y;
          break;
        }
      }
    }
    const int fill_top = static_cast<int>(std::lround(fill.y * scale));
    const int fill_bottom = static_cast<int>(std::lround((fill.y + fill.h) * scale)) - 1;
    Expect(first >= fill_top && last <= fill_bottom,
           "the count's ink stays inside its fill " + DescribeScale(scale) + ": ink rows " + std::to_string(first) +
               ".." + std::to_string(last) + ", fill rows " + std::to_string(fill_top) + ".." +
               std::to_string(fill_bottom));
    Expect(std::abs((first - fill_top) - (fill_bottom - last)) <= 1,
           "and sits in its middle " + DescribeScale(scale) + ": " + std::to_string(first - fill_top) + " rows above, " +
               std::to_string(fill_bottom - last) + " below");
  }
}

void TestAToolbarGlyphIsDrawnWholeOrNotAtAll() {
  EnsureDummySdlVideoInitialized();
  const Theme theme = render::MakeDefaultTheme();
  const TextRenderer text;
  SoftwareCanvas canvas(96, 96);
  const SDL_FPoint origin{32.0f, 32.0f};
  constexpr int kLargest = 30;
  const bool recording = render::PaintOverrunRecordingEnabled();
  render::SetPaintOverrunRecording(true);
  for (int index = 1; index <= static_cast<int>(workspace::ToolbarGlyph::Sync); ++index) {
    const workspace::ToolbarGlyph glyph = static_cast<workspace::ToolbarGlyph>(index);
    const std::string name = "glyph " + std::to_string(index);
    const auto paint = [&](float w, float h) {
      SDL_SetRenderDrawColor(canvas.renderer(), 0, 0, 0, 255);
      SDL_RenderClear(canvas.renderer());
      (void)render::TakePaintOverruns();
      workspace::PaintToolbarButton(
          canvas.renderer(),
          workspace::ToolbarButtonPaint{.rect = SDL_FRect{origin.x, origin.y, w, h}, .glyph = glyph}, theme, text);
      return render::TakePaintOverruns().empty();
    };
    const auto inked = [&](float w, float h) {
      for (int y = 0; y < static_cast<int>(h); ++y) {
        for (int x = 0; x < static_cast<int>(w); ++x) {
          const SDL_Color pixel =
              canvas.PixelAt(static_cast<int>(origin.x) + x, static_cast<int>(origin.y) + y);
          if (pixel.r != 0 || pixel.g != 0 || pixel.b != 0) {
            return true;
          }
        }
      }
      return false;
    };
    for (int w = 1; w <= kLargest; ++w) {
      for (int h = 1; h <= kLargest; ++h) {
        Expect(paint(static_cast<float>(w), static_cast<float>(h)),
               name + " draws inside a " + std::to_string(w) + "x" + std::to_string(h) +
                   " button or not at all (soak 599992b401d6)");
      }
    }
    const SDL_FPoint smallest = workspace::SmallestButtonHolding(glyph);
    if (smallest.x <= 0.0f) {
      continue;
    }
    Expect(paint(smallest.x, smallest.y) && inked(smallest.x, smallest.y),
           name + " is drawn in the smallest button said to hold it");
    Expect(paint(smallest.x - 1.0f, static_cast<float>(kLargest)) && !inked(smallest.x - 1.0f, kLargest),
           name + " is left out of a button one pixel too narrow");
    Expect(paint(static_cast<float>(kLargest), smallest.y - 1.0f) && !inked(kLargest, smallest.y - 1.0f),
           name + " is left out of a button one pixel too short");
  }
  render::SetPaintOverrunRecording(recording);
}

void TestAnEditorBannerInANarrowPaneDrawsInsideItsStrip() {
  EnsureDummySdlVideoInitialized();
  const Theme theme = render::MakeDefaultTheme();
  const TextRenderer text;
  SoftwareCanvas canvas(400, 96);
  using Kind = workspace::EditorBannerState::Kind;
  const bool recording = render::PaintOverrunRecordingEnabled();
  render::SetPaintOverrunRecording(true);
  for (const Kind kind : {Kind::ExternalChange, Kind::OpenFailed}) {
    for (int width = 1; width <= 320; ++width) {
      workspace::PreparedFrameState::EditorAreaChromePaint::Banner banner;
      banner.shown = true;
      banner.strip = SDL_FRect{40.0f, 32.0f, static_cast<float>(width), ui::kHeaderHeight};
      banner.message = "main.cpp changed on disk.";
      banner.tone = workspace::EditorBannerTone(kind);
      banner.buttons = workspace::ComputeEditorBannerButtonRects(banner.strip, workspace::EditorBannerButtonsFor(kind));
      banner.dismiss_hovered = true;
      (void)render::TakePaintOverruns();
      workspace::PaintEditorBanner(canvas.renderer(), banner, theme, text);
      std::string outside;
      for (const render::PaintOverrun& overrun : render::TakePaintOverruns()) {
        outside += " [" + overrun.element + " drew x=" + std::to_string(overrun.draw_logical.x) + " w=" +
                   std::to_string(overrun.draw_logical.w) + "]";
      }
      Expect(outside.empty(), "a banner " + std::to_string(width) +
                                  " wide draws nothing outside its strip (soak 5a99491ab1b0):" + outside);
    }
  }
  render::SetPaintOverrunRecording(recording);
}

void TestAGlyphToggleDrawsOffMutedAndOnPrimary() {
  EnsureDummySdlVideoInitialized();
  const Theme theme = render::MakeDefaultTheme();
  const TextRenderer text;
  const auto inks = [&](workspace::ToolbarItemKind kind, bool active) {
    SoftwareCanvas canvas(64, 64);
    const SDL_FRect rect{8.0f, 8.0f, ui::kGlyphButtonWidth, ui::kControlHeight};
    SDL_SetRenderDrawColor(canvas.renderer(), 0, 0, 0, 255);
    SDL_RenderClear(canvas.renderer());
    workspace::PaintToolbarButton(
        canvas.renderer(),
        workspace::ToolbarButtonPaint{.rect = rect, .glyph = workspace::ToolbarGlyph::Check, .kind = kind, .active = active},
        theme, text);
    std::vector<std::uint32_t> found;
    for (int y = static_cast<int>(rect.y); y < static_cast<int>(rect.y + rect.h); ++y) {
      for (int x = static_cast<int>(rect.x); x < static_cast<int>(rect.x + rect.w); ++x) {
        const SDL_Color pixel = canvas.PixelAt(x, y);
        const std::uint32_t packed = (std::uint32_t{pixel.r} << 16) | (std::uint32_t{pixel.g} << 8) | pixel.b;
        if (std::ranges::find(found, packed) == found.end()) {
          found.push_back(packed);
        }
      }
    }
    return found;
  };
  const auto pack = [](SDL_Color color) {
    return (std::uint32_t{color.r} << 16) | (std::uint32_t{color.g} << 8) | color.b;
  };
  const auto holds = [](const std::vector<std::uint32_t>& colors, std::uint32_t color) {
    return std::ranges::find(colors, color) != colors.end();
  };
  const std::vector<std::uint32_t> toggle_off = inks(workspace::ToolbarItemKind::Toggle, false);
  const std::vector<std::uint32_t> toggle_on = inks(workspace::ToolbarItemKind::Toggle, true);
  const std::vector<std::uint32_t> action = inks(workspace::ToolbarItemKind::Glyph, false);
  Expect(holds(toggle_off, pack(theme.text_muted)) && !holds(toggle_off, pack(theme.text_secondary)) &&
             !holds(toggle_off, pack(theme.row_highlight)),
         "a glyph toggle that is off draws its glyph muted, on no fill");
  Expect(holds(toggle_on, pack(theme.text_primary)) && holds(toggle_on, pack(theme.row_highlight)),
         "a glyph toggle that is on draws its glyph primary on the neutral fill");
  Expect(holds(action, pack(theme.text_secondary)) && !holds(action, pack(theme.text_muted)),
         "a glyph action keeps its secondary ink");
}

void TestGalleryHoldsEveryGlyphPrimitive() {
  const std::set<std::string> defined = GlyphPrimitivesInTheHeader();
  Expect(defined.size() >= 20, "the glyph scan should find the primitives header's glyphs, found " +
                                   std::to_string(defined.size()));
  std::set<std::string> shown;
  for (const GlyphSpec& glyph : GlyphSpecs(render::MakeDefaultTheme())) {
    shown.insert(glyph.primitive);
  }
  std::string missing;
  for (const std::string& name : defined) {
    if (!shown.contains(name)) {
      missing += " Draw" + name + "Glyph";
    }
  }
  Expect(missing.empty(), "every glyph primitive is on the gallery's contact sheet; add:" + missing);
}

}

void RegisterComponentGalleryTests(std::vector<TestCase>& tests) {
  AddTest(tests, "ComponentGallery/RendersEveryComponentInsideItsElement",
          TestGalleryRendersEveryComponentInsideItsElement);
  AddTest(tests, "ComponentGallery/HoldsEveryGlyphPrimitive", TestGalleryHoldsEveryGlyphPrimitive);
  AddTest(tests, "ComponentGallery/AToolbarGlyphIsDrawnWholeOrNotAtAll", TestAToolbarGlyphIsDrawnWholeOrNotAtAll);
  AddTest(tests, "ComponentGallery/AnEditorBannerInANarrowPaneDrawsInsideItsStrip",
          TestAnEditorBannerInANarrowPaneDrawsInsideItsStrip);
  AddTest(tests, "ComponentGallery/AGlyphToggleDrawsOffMutedAndOnPrimary", TestAGlyphToggleDrawsOffMutedAndOnPrimary);
  AddTest(tests, "ComponentGallery/EveryRailGlyphDeclaresItsFirstInkedRow", TestEveryRailGlyphDeclaresItsFirstInkedRow);
  AddTest(tests, "ComponentGallery/ARailBadgeNeverCoversItsGlyph", TestARailBadgeNeverCoversItsGlyph);
  AddTest(tests, "ComponentGallery/ABadgesCountFitsItsFillAndSitsInItsMiddle",
          TestABadgesCountFitsItsFillAndSitsInItsMiddle);
}

}
