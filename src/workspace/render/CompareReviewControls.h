#pragma once

#include <SDL3/SDL.h>

#include <array>
#include <cstddef>
#include <optional>
#include <string_view>

#include "compare/BranchReviewStateTypes.h"
#include "workspace/UiMetrics.h"
#include "workspace/state/WorkspaceTabState.h"

namespace microide::render {
class TextRenderer;
}

namespace microide::workspace {

struct CompareControlGeometry {
  SDL_FRect surface{};
  float rows_y = 0.0f;
  float line_height = 14.0f;
  float right_x = 0.0f;
  float gutter_width = 0.0f;
  float right_width = 0.0f;
  bool show_vertical = false;
};

template <typename SurfaceLayout>
CompareControlGeometry MakeCompareControlGeometry(const SDL_FRect& surface, const SurfaceLayout& layout) {
  return CompareControlGeometry{
      .surface = surface,
      .rows_y = layout.rows_y,
      .line_height = layout.line_height,
      .right_x = layout.right_x,
      .gutter_width = layout.gutter_width,
      .right_width = layout.right_width,
      .show_vertical = layout.show_vertical,
  };
}

inline constexpr std::string_view kCompareNoteEditLabel = "Edit";
inline constexpr std::string_view kCompareNoteDeleteLabel = "Delete";
std::string_view CompareNoteCaption(const CompareTabState& compare_tab, int note_hunk);
bool CompareNoteSent(const CompareTabState& compare_tab, int note_hunk);

std::string_view CompareHunkToggleLabel(compare::BranchReviewMarkerStatus status);

inline constexpr std::size_t kComparePositionBytes = 64;
std::string_view CompareHeaderPosition(const CompareTabState& compare_tab,
                                       std::array<char, kComparePositionBytes>& buffer);

inline constexpr std::size_t kCompareHeaderFactsBytes = 512;
struct CompareHeaderFactsText {
  std::string_view facts;
  std::size_t stable_length = 0;
};
CompareHeaderFactsText CompareHeaderFacts(const CompareTabState& compare_tab,
                                          std::array<char, kCompareHeaderFactsBytes>& buffer);

struct CompareHeaderText {
  std::string_view facts;
  std::size_t primary_length = 0;
  std::size_t stable_length = 0;
  SDL_FRect rect{};
  SDL_FRect stable_rect{};
  SDL_FRect changing_rect{};
  float text_y = 0.0f;
};
CompareHeaderText LayOutCompareHeaderText(const render::TextRenderer& text_renderer,
                                          const SDL_FRect& status,
                                          const CompareTabState& compare_tab,
                                          std::array<char, kCompareHeaderFactsBytes>& facts_buffer);

bool CompareFileFullyReviewed(const CompareTabState& compare_tab);
compare::BranchReviewMarkerStatus CompareHunkReviewStatus(const CompareTabState& compare_tab, int hunk);
bool CompareHunkHasNote(const CompareTabState& compare_tab, int hunk);
bool CompareHunkShowsReviewButtons(const CompareTabState& compare_tab, int hunk);
int CompareHunkStartingAt(const CompareTabState& compare_tab, std::size_t presentation_row);
int CompareHunkControlsOnRow(const CompareTabState& compare_tab, const DiffWrapRow& wrap, int visible_row);
int CompareHunkOfPresentationRow(const CompareTabState& compare_tab, std::size_t presentation_row);

inline constexpr float kCompareHunkActionsWidth = 2.0f * ui::kGlyphButtonWidth;

struct CompareHunkReviewRects {
  std::optional<SDL_FRect> toggle;
  std::optional<SDL_FRect> comment;
};
CompareHunkReviewRects BuildCompareHunkReviewRects(const CompareControlGeometry& geometry,
                                                   const CompareTabState& compare_tab,
                                                   int hunk,
                                                   int visible_row);

struct CompareNoteActionRects {
  SDL_FRect block{};
  SDL_FRect edit{};
  SDL_FRect remove{};
  float text_x = 0.0f;
  float text_right_edge = 0.0f;
};
CompareNoteActionRects BuildCompareNoteActionRects(const render::TextRenderer& text_renderer,
                                                   const CompareControlGeometry& geometry,
                                                   int visible_row);

struct CompareClippedNote {
  std::string_view text;
  SDL_FRect block{};
};
std::optional<CompareClippedNote> CompareClippedNoteAt(const render::TextRenderer& text_renderer,
                                                       const CompareControlGeometry& geometry,
                                                       const CompareTabState& compare_tab,
                                                       float x,
                                                       float y);

struct CompareControlHit {
  CompareHoverKind kind = CompareHoverKind::HunkToggleReviewed;
  std::size_t presentation_row = 0;
  int hunk = -1;
  SDL_FRect rect{};
};
struct CompareControlRow {
  std::size_t presentation_row = 0;
  const compare::ComparePresentationRow* row = nullptr;
  bool note = false;
  int controls_hunk = -1;
};
std::optional<CompareControlRow> CompareControlRowAt(const CompareTabState& compare_tab, int visible_row);

std::optional<CompareControlHit> CompareControlAt(const render::TextRenderer& text_renderer,
                                                  const CompareControlGeometry& geometry,
                                                  const CompareTabState& compare_tab,
                                                  float x,
                                                  float y);
int CompareHoverRowAtY(const CompareControlGeometry& geometry, const CompareTabState& compare_tab, float y);
int CompareHoveredHunk(const CompareTabState& compare_tab);

}
