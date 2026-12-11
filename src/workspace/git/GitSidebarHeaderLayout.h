#pragma once

#include <SDL3/SDL.h>

#include "workspace/state/WorkspaceSidebarState.h"

namespace microide::workspace::git_sidebar_header {

inline constexpr float kInset = 10.0f;
inline constexpr float kCommitButtonWidth = 72.0f;
inline constexpr float kSummaryLineHeight = 17.0f;

struct ChangesHeader {
  SDL_FRect branch_chip{};
  SDL_FRect message_field{};
  SDL_FRect commit_button{};
  float bottom = 0.0f;
};

ChangesHeader LayOutChangesHeader(const SDL_FRect& sidebar_rect, bool repository);

struct SectionActions {
  SDL_FRect stage_all{};
  SDL_FRect discard_all{};
};

SectionActions LayOutSectionActions(const SDL_FRect& header_row);

struct SectionActionRow {
  GitSidebarEntry::Section section = GitSidebarEntry::Section::Changed;
  SDL_FRect row{};
  SectionActions actions;
};

}
