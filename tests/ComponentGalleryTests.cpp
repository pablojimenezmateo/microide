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
#include "workspace/PanelHeader.h"
#include "workspace/SidebarRail.h"
#include "workspace/ToolbarLayout.h"
#include "workspace/UiMetrics.h"
#include "workspace/WorkspaceLayout.h"
#include "workspace/registries/WorkspaceSidebarRegistry.h"
#include "workspace/EmptyStateRow.h"
#include "workspace/render/EditorBannerPaint.h"
#include "workspace/render/EmptyStateRowPaint.h"
#include "workspace/render/HoverCardPaint.h"
#include "workspace/render/MarkdownHoverCard.h"
#include "workspace/render/SignatureHelpCard.h"
#include "workspace/assist/SignatureHelpView.h"
#include "workspace/lsp/HoverPresentation.h"
#include "workspace/render/PreparedFrameState.h"
#include "workspace/render/PromptDialogPaint.h"
#include "workspace/render/SidebarListPaint.h"
#include "workspace/render/SidebarRailPaint.h"
#include "workspace/render/ToolbarPaint.h"
#include "workspace/render/WorkspaceShellRenderPrimitives.h"
#include "workspace/state/WorkspaceProjectState.h"

#include <SDL3/SDL.h>

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <regex>
#include <set>
#include <string>
#include <string_view>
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
      {"List", "List, output channel", plain(DrawListGlyph)},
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
      {.id = "deploy", .label = "Deploy", .mode = workspace::SidebarMode::Plugin},
      {.id = "notes", .label = "Notes", .mode = workspace::SidebarMode::Plugin},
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
          BannerCell("info", Kind::ReloadedNotice, "Reloaded main.cpp from disk.", std::nullopt, false),
          BannerCell("info, close under the pointer", Kind::ReloadedNotice, "Reloaded main.cpp from disk.",
                     std::nullopt, true),
          BannerCell("error", Kind::OpenFailed, "Could not read main.cpp: permission denied.", std::nullopt, false),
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
                               SDL_FRect{cell.x + 60.0f, cell.y + 20.0f, 32.0f, 18.0f},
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

std::vector<GallerySection> GallerySections(const Theme& theme) {
  std::vector<GallerySection> sections;
  sections.push_back(TextActionSection());
  sections.push_back(PickOneSection());
  sections.push_back(GlyphButtonSection());
  sections.push_back(GlyphSection(theme));
  sections.push_back(GallerySection{
      .title = "List rows, section headers, and the rail with its badges",
      .cells = {
          ListCell(),
          RailCell("rail: Files active, Changes under the pointer", "tree",
                   workspace::RailBadgeCounts{.changes = 3, .errors = 2, .failed_tests = 1, .needs_you = 1}, 2),
          RailCell("rail: a plugin view active, conflicts", "deploy",
                   workspace::RailBadgeCounts{.changes = 128, .conflicts = true, .errors = 12}, 0),
      }});
  sections.push_back(EmptyStateSection());
  sections.push_back(BannerSection());
  sections.push_back(HoverCardSection());
  sections.push_back(SignatureHelpSection());
  sections.push_back(PromptSection());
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

void TestAOneDigitRailBadgeClearsItsGlyph() {
#if !MICROIDE_HAS_SDL3_TTF
  return;
#endif
  EnsureDummySdlVideoInitialized();
  const Theme theme = render::MakeDefaultTheme();
  const SDL_FRect cell{0.0f, 0.0f, ui::kRailWidth + kGalleryRailPanelWidth, kGalleryRailHeight};
  SoftwareCanvas canvas(static_cast<int>(cell.w), static_cast<int>(cell.h));
  TextRenderer text;
  text.EnsureInitialized(canvas.renderer());
  const GalleryContext context{.renderer = canvas.renderer(), .theme = theme, .text = text};
  SDL_FRect item{};
  const auto fills_in_the_item = [&](const workspace::RailBadgeCounts& badges) {
    std::vector<render::RecordedDraw> draws;
    {
      const render::DrawRecorder recorder(draws, true);
      const workspace::SidebarRailLayout rail = PaintGalleryRail(context, cell, "tree", badges, 99);
      const workspace::RailItem* changes = rail.FindView("git");
      Expect(changes != nullptr, "the fixture rail shows the Changes item");
      item = changes != nullptr ? changes->rect : SDL_FRect{};
    }
    std::vector<SDL_FRect> fills;
    for (const render::RecordedDraw& draw : draws) {
      const SDL_FRect& at = draw.extent;
      if (draw.what.starts_with("fill at ") && at.x >= item.x && at.y >= item.y && at.x + at.w <= item.x + item.w &&
          at.y + at.h <= item.y + item.h) {
        fills.push_back(at);
      }
    }
    return fills;
  };
  const std::size_t plain = fills_in_the_item({}).size();
  for (const std::size_t count : {1u, 9u}) {
    const std::vector<SDL_FRect> badged = fills_in_the_item({.changes = count});
    Expect(badged.size() == plain + 1, "a count adds one fill to its rail item: the badge");
    const SDL_FRect badge = badged.back();
    const float strokes = 2.0f * kGlyphReach + 1.0f;
    const SDL_FRect glyph{std::floor(item.x + item.w * 0.5f) - kGlyphReach,
                          std::floor(item.y + item.h * 0.5f) - kGlyphReach, strokes, strokes};
    const bool overlaps = badge.x < glyph.x + glyph.w && glyph.x < badge.x + badge.w &&
                          badge.y < glyph.y + glyph.h && glyph.y < badge.y + badge.h;
    Expect(!overlaps,
           "a one-digit badge leaves its item's glyph whole: badge " + DescribeRect(badge) + ", glyph strokes " +
               DescribeRect(glyph));
    Expect(badge.x + badge.w <= item.x + item.w - ui::kAccentBar,
           "the badge leaves the active item's accent bar uncovered");
  }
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
  AddTest(tests, "ComponentGallery/AOneDigitRailBadgeClearsItsGlyph", TestAOneDigitRailBadgeClearsItsGlyph);
}

}
