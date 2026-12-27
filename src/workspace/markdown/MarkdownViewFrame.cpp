#include "workspace/markdown/MarkdownViewFrame.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

#include "project/NotesLibrary.h"
#include "render/DevicePixelSnap.h"
#include "workspace/WorkspaceProjectPresentation.h"
#include "workspace/UiMetrics.h"
#include "workspace/markdown/MarkdownViewService.h"
#include "workspace/state/ToolTab.h"
#include "workspace/render/DerivedDamage.h"

namespace microide::workspace {

namespace {

constexpr float kContentInset = 2.0f * ui::kGapL;

const editor::TextViewport* SourceViewport(const ProjectWorkspaceState& state, const std::filesystem::path& document) {
  const editor::TextViewport* loaded = nullptr;
  for (const EditorGroup& group : state.editor_groups) {
    for (std::size_t t = 0; t < group.open_tabs.size(); ++t) {
      const TabEntry& tab = group.open_tabs[t];
      if (tab.kind != TabEntry::Kind::Editor || !tab.editor_state.has_value() ||
          tab.editor_state->content != EditorTabState::Content::Ready || !SameDocument(tab.path, document)) {
        continue;
      }
      if (t == group.active_tab_index) {
        return &tab.editor_state->viewport;
      }
      loaded = loaded != nullptr ? loaded : &tab.editor_state->viewport;
    }
  }
  return loaded;
}

MarkdownFaceMetrics FaceMetrics(const render::TextRenderer& face) {
  return MarkdownFaceMetrics{.cell = face.CharWidth(),
                             .line = face.LineHeight(),
                             .bold_cell = face.Face(util::FontStyle::Bold).CharWidth(),
                             .italic_cell = face.Face(util::FontStyle::Italic).CharWidth(),
                             .bold_italic_cell = face.Face(util::FontStyle::BoldItalic).CharWidth()};
}


SDL_Texture* TextureOf(const MarkdownLayout& layout, const MarkdownRow& row, render::SurfaceTextureCache* textures) {
  if (row.kind != MarkdownRowKind::Image || textures == nullptr || row.image_slot >= layout.images.size()) {
    return nullptr;
  }
  const render::SurfaceTextureCache::Entry* entry = textures->Lookup(layout.images[row.image_slot].key);
  return entry == nullptr ? nullptr : entry->texture;
}

float RowTop(const PreparedFrameState::MarkdownViewPaint& view, const MarkdownRow& row) {
  return view.content.y + row.y - view.scroll;
}

std::optional<PreparedFrameState::MarkdownCodeActionsPaint> LayOutCodeActions(
    const PreparedFrameState::MarkdownViewPaint& view, const render::TextRenderer& ui, std::size_t index, float top) {
  const MarkdownRow& row = view.layout->rows[index];
  const float pad = ui::kGapM;
  const float paste_width = std::ceil(ui.MeasureWidth(kMarkdownPasteCodeLabel)) + 2.0f * pad;
  const float copy_width = std::ceil(ui.MeasureWidth(kMarkdownCopyCodeLabel)) + 2.0f * pad;
  const float block_right = view.content.x + std::min(row.right, view.content.w);
  const float right = block_right - view.layout->metrics.code_pad + pad;
  const SDL_FRect paste{right - paste_width, top, paste_width, row.height};
  const SDL_FRect copy{paste.x - ui::kGapS - copy_width, top, copy_width, row.height};
  if (copy.x < view.content.x + row.left) {
    return std::nullopt;
  }
  return PreparedFrameState::MarkdownCodeActionsPaint{.row = index, .block = row.block, .copy = copy, .paste = paste};
}

std::uint64_t RowFingerprint(const PreparedFrameState::MarkdownViewPaint& view, std::uint64_t style,
                             std::uint64_t generation, std::size_t index, float top, const SDL_Texture* texture,
                             const PreparedFrameState::MarkdownCodeActionsPaint* actions) {
  const MarkdownRow& row = view.layout->rows[index];
  MarkdownCodeActionKind hovered_action = MarkdownCodeActionKind::None;
  if (row.kind == MarkdownRowKind::CodeActions && view.hovered_action.block == row.block) {
    hovered_action = view.hovered_action.kind;
  }
  std::uint32_t hovered = 0;
  for (std::uint32_t s = 0; s < row.span_count && view.hovered_link != 0; ++s) {
    if (view.layout->spans[row.first_span + s].link == view.hovered_link) {
      hovered = view.hovered_link;
    }
  }
  return PaintFingerprint{}
      .Add(style)
      .Add(view.id)
      .Add(generation)
      .Add(index)
      .Add(top)
      .Add(hovered)
      .Add(static_cast<std::uint8_t>(hovered_action))
      .Add(row.kind == MarkdownRowKind::CodeActions && view.terminal_ready)
      .Add(actions != nullptr ? actions->copy : SDL_FRect{})
      .Add(actions != nullptr ? actions->paste : SDL_FRect{})
      .Add(reinterpret_cast<std::uintptr_t>(texture))
      .value();
}

void LayOutVisibleRows(PreparedFrameState::MarkdownViewPaint& view, const MarkdownViewFrameInputs& inputs) {
  if (view.layout == nullptr) {
    return;
  }
  std::vector<std::uint64_t> missing;
  const std::vector<MarkdownRow>& rows = view.layout->rows;
  view.first_row = view.layout->FirstRowAtOrBelow(view.scroll);
  view.end_row = view.first_row;
  for (; view.end_row < rows.size() && rows[view.end_row].y - view.scroll < view.content.h; ++view.end_row) {
    const MarkdownRow& row = rows[view.end_row];
    if (row.kind == MarkdownRowKind::CodeActions) {
      if (std::optional<PreparedFrameState::MarkdownCodeActionsPaint> laid_out =
              LayOutCodeActions(view, *inputs.ui, view.end_row, RowTop(view, row))) {
        view.code_actions.push_back(*laid_out);
      }
    }
    view.textures.push_back(TextureOf(*view.layout, row, inputs.textures));
    if (row.kind == MarkdownRowKind::Image && view.textures.back() == nullptr && inputs.textures != nullptr &&
        !inputs.textures->Requested(view.layout->images[row.image_slot].key)) {
      missing.push_back(view.layout->images[row.image_slot].key);
    }
  }
  if (!missing.empty()) {
    inputs.service->ReloadMissingImages(view.id, missing, inputs.textures->residency_generation());
  }
}

void KeyVisibleRows(const PreparedFrameState::MarkdownViewPaint& view, std::uint64_t style, std::uint64_t generation,
                    SDL_Renderer* renderer, std::vector<DerivedDamage::Unit>& units) {
  const SDL_FRect& pane = view.rect;
  units.push_back(DerivedDamage::Unit{.rect = render::SnapToDevicePixelsF(renderer, pane),
                                      .fingerprint = PaintFingerprint{}.Add(style).Add(pane).value()});
  auto actions = view.code_actions.begin();
  for (std::size_t index = view.first_row; index < view.end_row; ++index) {
    const MarkdownRow& row = view.layout->rows[index];
    const float top = RowTop(view, row);
    const bool has_actions = actions != view.code_actions.end() && actions->row == index;
    const SDL_FRect band{pane.x, std::max(pane.y, top), pane.w,
                         std::min(pane.y + pane.h, top + row.height) - std::max(pane.y, top)};
    if (band.h > 0.0f) {
      units.push_back(DerivedDamage::Unit{
          .rect = render::SnapToDevicePixelsF(renderer, band),
          .fingerprint = RowFingerprint(view, style, generation, index, top, view.textures[index - view.first_row],
                                        has_actions ? &*actions : nullptr)});
    }
    actions += has_actions ? 1 : 0;
  }
}

void ClearUnshown(PreparedFrameState& frame, std::size_t from) {
  for (std::size_t g = from; g < frame.markdown_views.size(); ++g) {
    frame.markdown_views[g] = PreparedFrameState::MarkdownViewPaint{};
  }
}

}

MarkdownScope MarkdownScopeOf(const ProjectWorkspaceState& state, const std::filesystem::path& document) {
  const std::filesystem::path root = state.root.lexically_normal();
  if (project::notes::NoteFolderOf(document).has_value()) {
    const bool local_project = !root.empty() && state.id.remote() == nullptr;
    return MarkdownScope{.local = true,
                         .kind = MarkdownTreeKind::Notes,
                         .tree = project::notes::NotesRoot(),
                         .project_root = local_project ? root : std::filesystem::path{}};
  }
  if (!root.empty() && InsideTree(document, root)) {
    return MarkdownScope{.local = state.id.remote() == nullptr, .kind = MarkdownTreeKind::Project, .tree = root};
  }
  return MarkdownScope{.local = true, .kind = MarkdownTreeKind::Folder, .tree = document.parent_path()};
}

bool AnyMarkdownViewTab(const ProjectWorkspaceState& state) {
  return std::any_of(state.editor_groups.begin(), state.editor_groups.end(), [](const EditorGroup& group) {
    return std::any_of(group.open_tabs.begin(), group.open_tabs.end(),
                       [](const TabEntry& tab) { return tab.kind == TabEntry::Kind::MarkdownView; });
  });
}

SDL_FRect MarkdownViewContentRect(const SDL_FRect& pane) {
  return SDL_FRect{pane.x + kContentInset, pane.y + kContentInset, std::max(0.0f, pane.w - 2.0f * kContentInset),
                   std::max(0.0f, pane.h - 2.0f * kContentInset)};
}

MarkdownLayoutMetrics MarkdownViewMetrics(const render::TextRenderer& ui, const render::TextRenderer& code,
                                          const MarkdownViewService& service, float content_width) {
  const MarkdownFaceMetrics ui_face = FaceMetrics(ui);
  const MarkdownHeadingFaces& headings = service.HeadingFaces();
  return MarkdownLayoutMetrics{
      .width = std::floor(content_width),
      .ui = ui_face,
      .code = FaceMetrics(code),
      .heading1 = headings.level1 != nullptr ? FaceMetrics(*headings.level1) : ui_face,
      .heading2 = headings.level2 != nullptr ? FaceMetrics(*headings.level2) : ui_face,
      .block_gap = ui::kGapL,
      .item_gap = ui::kGapXs,
      .list_indent = 3.0f * ui_face.cell,
      .quote_indent = 2.0f * ui_face.cell,
      .cell_pad = ui::kGapM,
      .code_pad = ui::kGapL,
      .edge = 1.0f,
  };
}

void PrepareMarkdownViewFrame(PreparedFrameState& frame, const MarkdownViewFrameInputs& inputs) {
  std::vector<DerivedDamage::Unit>& units = frame.derived_damage.Begin(DerivedSurface::MarkdownView);
  MarkdownViewService* service = inputs.service;
  const ProjectWorkspaceState& state = *inputs.state;
  if (service == nullptr) {
    ClearUnshown(frame, 0);
    frame.derived_damage.Commit(DerivedSurface::MarkdownView, inputs.damage);
    return;
  }
  std::vector<MarkdownViewService::ViewId>& live = frame.markdown_view_ids;
  live.clear();
  for (const EditorGroup& group : state.editor_groups) {
    for (const TabEntry& tab : group.open_tabs) {
      if (tab.kind == TabEntry::Kind::MarkdownView) {
        live.push_back(tab.stable_id);
        if (const std::filesystem::path* bound = service->Document(tab.stable_id); bound == nullptr || *bound != tab.path) {
          service->Open(tab.stable_id, tab.path, MarkdownScopeOf(state, tab.path));
        }
      }
    }
  }
  service->Retain(live);
  const TerminalPaneState* terminal = state.active_terminal_pane();
  const bool terminal_ready = terminal != nullptr && terminal->session.running();
  service->SyncHeadingFaces(*inputs.ui, inputs.renderer, inputs.scale_x, inputs.scale_y);
  const std::uint64_t style = PaintFingerprint{}
                                  .Add(render::ThemeToken(*inputs.theme))
                                  .Add(inputs.ui->MetricsGeneration())
                                  .Add(inputs.code->MetricsGeneration())
                                  .value();
  for (std::size_t g = 0; g < frame.markdown_views.size(); ++g) {
    PreparedFrameState::MarkdownViewPaint& view = frame.markdown_views[g];
    const bool fronted = g < state.editor_groups.size() && state.editor_groups[g].has_active_tab() &&
                         state.editor_groups[g].active_tab().kind == TabEntry::Kind::MarkdownView;
    if (!fronted) {
      view = PreparedFrameState::MarkdownViewPaint{};
      continue;
    }
    const TabEntry& tab = state.editor_groups[g].active_tab();
    const SDL_FRect pane = FocusedGroupSurface(*inputs.layout, state.editor_split, g);
    if (pane.w <= 0.0f || pane.h <= 0.0f) {
      view = PreparedFrameState::MarkdownViewPaint{};
      continue;
    }
    const SDL_FRect content = MarkdownViewContentRect(pane);
    const MarkdownLayoutMetrics metrics = MarkdownViewMetrics(*inputs.ui, *inputs.code, *service, content.w);
    if (const editor::TextViewport* source = SourceViewport(state, tab.path); source != nullptr) {
      service->Show(tab.stable_id, MarkdownViewSourceOf(*source), metrics, content.h);
      service->Follow(tab.stable_id, source->VisualRowLineIndex(source->scroll_line()));
    }
    view.shown = true;
    view.id = tab.stable_id;
    view.rect = pane;
    view.content = content;
    view.layout = service->SharedLayout(tab.stable_id);
    if (view.layout != nullptr && !view.layout->metrics.SameFacesAs(metrics)) {
      view.layout.reset();
    }
    view.scroll = service->Scroll(tab.stable_id);
    view.terminal_ready = terminal_ready;
    view.code_actions.clear();
    view.heading1 = service->HeadingFaces().level1.get();
    view.heading2 = service->HeadingFaces().level2.get();
    view.first_row = 0;
    view.end_row = 0;
    view.textures.clear();
    LayOutVisibleRows(view, inputs);
  }
  if (inputs.pointer.has_value()) {
    (void)HoverMarkdownView(*service, HitMarkdownView(frame, inputs.pointer->x, inputs.pointer->y));
  }
  for (PreparedFrameState::MarkdownViewPaint& view : frame.markdown_views) {
    if (view.shown) {
      view.hovered_link = service->HoveredLink(view.id);
      view.hovered_action = service->HoveredCodeAction(view.id);
      KeyVisibleRows(view, style, service->LayoutGeneration(view.id), inputs.renderer, units);
    }
  }
  std::array<MarkdownViewService::ViewId, kMaxEditorGroups> shown{};
  std::size_t shown_count = 0;
  for (const PreparedFrameState::MarkdownViewPaint& view : frame.markdown_views) {
    if (view.shown) {
      shown[shown_count++] = view.id;
    }
  }
  service->KeepHoverOn(std::span(shown.data(), shown_count));
  frame.derived_damage.Commit(DerivedSurface::MarkdownView, inputs.damage);
}

std::optional<MarkdownViewHit> HitMarkdownView(const PreparedFrameState& frame, float x, float y) {
  const SDL_FPoint point{x, y};
  for (std::size_t g = 0; g < frame.markdown_views.size(); ++g) {
    const PreparedFrameState::MarkdownViewPaint& view = frame.markdown_views[g];
    if (!view.shown || !SDL_PointInRectFloat(&point, &view.rect)) {
      continue;
    }
    const bool in_content = view.layout != nullptr && SDL_PointInRectFloat(&point, &view.content);
    for (const PreparedFrameState::MarkdownCodeActionsPaint& actions : view.code_actions) {
      if (!in_content) {
        break;
      }
      const MarkdownCodeActionKind kind = SDL_PointInRectFloat(&point, &actions.copy)    ? MarkdownCodeActionKind::Copy
                                          : SDL_PointInRectFloat(&point, &actions.paste) ? MarkdownCodeActionKind::PasteToTerminal
                                                                                          : MarkdownCodeActionKind::None;
      if (kind != MarkdownCodeActionKind::None) {
        return MarkdownViewHit{.group = g, .id = view.id, .link = 0, .action = {.block = actions.block, .kind = kind}};
      }
    }
    return MarkdownViewHit{
        .group = g,
        .id = view.id,
        .link = in_content ? view.layout->LinkAt(x - view.content.x, y - view.content.y + view.scroll) : 0u};
  }
  return std::nullopt;
}

bool HoverMarkdownView(MarkdownViewService& service, const std::optional<MarkdownViewHit>& hit) {
  const MarkdownViewHit hovered = hit.value_or(MarkdownViewHit{});
  const bool link_changed = service.SetHoveredLink(hovered.id, hovered.link);
  return service.SetHoveredCodeAction(hovered.id, hovered.action) || link_changed;
}

}
