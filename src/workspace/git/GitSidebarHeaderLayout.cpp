#include "workspace/git/GitSidebarHeaderLayout.h"

#include <algorithm>

#include "workspace/SidebarMetrics.h"
#include "workspace/UiMetrics.h"
#include "workspace/WorkspaceLayout.h"

namespace microide::workspace::git_sidebar_header {

ChangesHeader LayOutChangesHeader(const SDL_FRect& sidebar_rect, bool repository) {
  ChangesHeader header;
  header.bottom = sidebar_rect.y + ui::kHeaderHeight + ui::kGapS;
  if (!repository || sidebar_rect.w <= 0.0f || sidebar_rect.h <= 0.0f) {
    return header;
  }
  const float x = sidebar_rect.x + ui::kGapL;
  const float width = std::max(0.0f, sidebar_rect.w - ui::kGapL * 2.0f);
  const float limit = sidebar_rect.y + sidebar_rect.h;
  float y = header.bottom;
  if (y + ui::kControlHeight > limit) {
    return header;
  }
  header.branch_chip = SDL_FRect{sidebar_rect.x + kSidebarRowInset, y,
                                 std::max(0.0f, sidebar_rect.w - kSidebarRowInset * 2.0f), ui::kControlHeight};
  y += ui::kControlHeight + ui::kGapM;
  header.bottom = y;
  if (y + ui::kControlHeight > limit) {
    return header;
  }
  const float button_width = std::min(kCommitButtonWidth, width);
  header.commit_button = SDL_FRect{x + width - button_width, y, button_width, ui::kControlHeight};
  header.message_field = SDL_FRect{x, y, std::max(0.0f, width - button_width - ui::kGapS), ui::kControlHeight};
  header.bottom = y + ui::kControlHeight + ui::kGapL;
  return header;
}

SectionActions LayOutSectionActions(const SDL_FRect& header_row) {
  if (header_row.w < 3.0f * ui::kGlyphButtonWidth || header_row.h <= 0.0f) {
    return {};
  }
  const float right = header_row.x + header_row.w - ui::kGapS;
  const float height = std::min(ui::kGlyphButtonHeight, header_row.h);
  const float y = header_row.y + std::max(0.0f, (header_row.h - height) * 0.5f);
  SectionActions actions;
  actions.discard_all = SDL_FRect{right - ui::kGlyphButtonWidth, y, ui::kGlyphButtonWidth, height};
  actions.stage_all = SDL_FRect{actions.discard_all.x - ui::kGlyphButtonWidth, y, ui::kGlyphButtonWidth, height};
  return actions;
}

}
