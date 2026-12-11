#include "workspace/ProjectSearchPanelLayout.h"

#include <algorithm>
#include <cmath>
#include "workspace/UiMetrics.h"

namespace microide::workspace::project_search_panel {

namespace {

constexpr float kButtonGap = ui::kGapS;
constexpr float kModeShare = 0.24f;
constexpr float kCaseShare = 0.30f;
constexpr float kHiddenShare = 0.28f;

constexpr SDL_FRect kEmpty{0.0f, 0.0f, 0.0f, 0.0f};

SDL_FRect MakeRect(float x, float y, float w, float h) { return SDL_FRect{x, y, w, h}; }

bool RowFits(const SDL_FRect& sidebar_rect, float top, float height) {
  return top + height <= sidebar_rect.h;
}

SDL_FRect FieldRect(const SDL_FRect& sidebar_rect, float top) {
  if (!RowFits(sidebar_rect, top, kFieldHeight)) {
    return kEmpty;
  }
  return MakeRect(sidebar_rect.x + kInset, sidebar_rect.y + top,
                  std::max(0.0f, sidebar_rect.w - kInset * 2.0f), kFieldHeight);
}

float ButtonRowWidth(const SDL_FRect& sidebar_rect) {
  return std::max(0.0f, sidebar_rect.w - kInset * 2.0f - kButtonGap * 3.0f);
}

}

SDL_FRect QueryRect(const SDL_FRect& sidebar_rect) { return FieldRect(sidebar_rect, kQueryTop); }

SDL_FRect StatusRect(const SDL_FRect& sidebar_rect, bool scope_expanded, float line_height) {
  const float top = StatusTop(scope_expanded);
  if (!RowFits(sidebar_rect, top, line_height)) {
    return kEmpty;
  }
  return MakeRect(sidebar_rect.x + kInset, sidebar_rect.y + top, std::max(0.0f, sidebar_rect.w - kInset * 2.0f),
                  line_height);
}

SDL_FRect ReplaceRect(const SDL_FRect& sidebar_rect) {
  SDL_FRect field = FieldRect(sidebar_rect, kReplaceTop);
  if (field.h <= 0.0f) {
    return kEmpty;
  }
  field.w = std::max(0.0f, field.w - kReplaceAllButtonWidth - kButtonGap);
  return field;
}

SDL_FRect ReplaceAllButtonRect(const SDL_FRect& sidebar_rect) {
  const SDL_FRect field = ReplaceRect(sidebar_rect);
  if (field.h <= 0.0f) {
    return kEmpty;
  }
  return MakeRect(field.x + field.w + kButtonGap, field.y, kReplaceAllButtonWidth, kFieldHeight);
}

SDL_FRect IncludeRect(const SDL_FRect& sidebar_rect, bool scope_expanded) {
  return scope_expanded ? FieldRect(sidebar_rect, kIncludeTop) : kEmpty;
}

SDL_FRect ExcludeRect(const SDL_FRect& sidebar_rect, bool scope_expanded) {
  return scope_expanded ? FieldRect(sidebar_rect, kExcludeTop) : kEmpty;
}

SDL_FRect ModeButtonRect(const SDL_FRect& sidebar_rect) {
  if (!RowFits(sidebar_rect, kButtonTop, kButtonHeight)) {
    return kEmpty;
  }
  const float available = ButtonRowWidth(sidebar_rect);
  return MakeRect(sidebar_rect.x + kInset, sidebar_rect.y + kButtonTop,
                  std::floor(available * kModeShare), kButtonHeight);
}

SDL_FRect CaseButtonRect(const SDL_FRect& sidebar_rect) {
  const float available = ButtonRowWidth(sidebar_rect);
  const SDL_FRect mode_rect = ModeButtonRect(sidebar_rect);
  if (mode_rect.h <= 0.0f) {
    return kEmpty;
  }
  return MakeRect(mode_rect.x + mode_rect.w + kButtonGap, mode_rect.y,
                  std::floor(available * kCaseShare), kButtonHeight);
}

SDL_FRect HiddenButtonRect(const SDL_FRect& sidebar_rect) {
  const float available = ButtonRowWidth(sidebar_rect);
  const SDL_FRect case_rect = CaseButtonRect(sidebar_rect);
  if (case_rect.h <= 0.0f) {
    return kEmpty;
  }
  return MakeRect(case_rect.x + case_rect.w + kButtonGap, case_rect.y,
                  std::floor(available * kHiddenShare), kButtonHeight);
}

SDL_FRect ScopeButtonRect(const SDL_FRect& sidebar_rect) {
  const float available = ButtonRowWidth(sidebar_rect);
  const SDL_FRect hidden_rect = HiddenButtonRect(sidebar_rect);
  if (hidden_rect.h <= 0.0f) {
    return kEmpty;
  }
  const float used = std::floor(available * kModeShare) + std::floor(available * kCaseShare) +
                     std::floor(available * kHiddenShare);
  return MakeRect(hidden_rect.x + hidden_rect.w + kButtonGap, hidden_rect.y,
                  std::max(0.0f, available - used), kButtonHeight);
}

}
