#pragma once

#include <functional>
#include <optional>

#include "workspace/shell/WorkspaceShell.h"

namespace microide::workspace {

class CompareMergeService;
class MenuCoordinator;

class MergeMouseCoordinator {
 public:
  struct Services {
    CompareMergeService& compare_merge;
    MenuCoordinator& menus;
  };

  struct Operations {
    std::function<workspace::MergeSurfaceLayout(const SDL_FRect&, const MergeTabState&)> compute_merge_surface_layout;
    std::function<ScrollSurfaceLayout(const SDL_FRect&, const workspace::MergeSurfaceLayout&, const MergeTabState&)>
        compute_merge_scroll_layout;
    std::function<workspace::MergeInteractionLayout(const SDL_FRect&, const workspace::MergeSurfaceLayout&,
                                                    MergeTabState&)>
        build_merge_interaction_layout;
    std::function<MergeHeader(const SDL_FRect&, const MergeTabState&)> merge_header;
    std::function<bool(ActionId, const std::vector<std::string>&, ActionSource)> execute_action;
    std::function<SDL_FRect(const workspace::MergeSurfaceLayout&, const workspace::MergeInteractionLayout&,
                            const MergeTabState&, const MergeTrackedConflict&, bool)>
        build_merge_source_action_button_rect;
    std::function<std::array<SDL_FRect, 4>(const workspace::MergeSurfaceLayout&,
                                           const workspace::MergeInteractionLayout&, const MergeTrackedConflict&)>
        build_merge_result_action_button_rects;
    std::function<std::optional<std::string>()> read_primary_selection_text;
    std::function<void(MergeTabState&)> update_merge_tracking_after_viewport_edit;
    std::function<void()> note_active_editable_edit;
    std::function<void()> request_frame;
    std::function<void()> clear_drag_state;
    std::function<std::optional<std::size_t>(const MergeTabState&, std::size_t, bool)>
        find_merge_tracked_conflict_at_source_line;
    std::function<std::optional<std::size_t>(const MergeTabState&, std::size_t)>
        find_merge_tracked_conflict_at_result_line;
    std::function<void()> reveal_active_merge_selection;
    std::function<std::optional<MergeHoverState>(const workspace::MergeSurfaceLayout&,
                                                 const workspace::MergeInteractionLayout&, const MergeTabState&, float,
                                                 float)>
        classify_merge_hover_state;
    std::function<void()> reset_caret_blink;
  };

  MergeMouseCoordinator(ProjectWorkspaceState& state,
                        InteractionState& interaction_state,
                        Services services,
                        Operations operations);

  bool HandleButtonDown(const SDL_Event& event, const SDL_FRect& surface);
  bool HandleDrag(const SDL_Event& event, const SDL_FRect& surface);
  bool HandleHoverMotion(const SDL_Event& event, const SDL_FRect& surface);
  bool HandleSelectionMotion(const SDL_Event& event, const SDL_FRect& surface);
  bool HandleWheel(const SDL_Event& event,
                   const SDL_FRect& surface,
                   MergeTabState& merge_tab,
                   int vertical_ticks,
                   int horizontal_ticks);

 private:
  struct ClampedLayout {
    workspace::MergeSurfaceLayout surface;
    ScrollSurfaceLayout scroll;
  };

  MergeTabState* ActiveMergeTab() const;
  std::optional<compare::MergeChoice> ChoiceButtonAt(const MergeTabState& merge_tab,
                                                     const workspace::MergeSurfaceLayout& surface_layout,
                                                     const workspace::MergeInteractionLayout& interaction, float x,
                                                     float y) const;
  ClampedLayout ClampScrollToLayout(const SDL_FRect& surface, MergeTabState& merge_tab) const;
  bool HoverWhatIsUnder(const SDL_FRect& surface, MergeTabState& merge_tab, float x, float y, bool pointer_hovers);

  ProjectWorkspaceState& state_;
  InteractionState& interaction_state_;
  Services services_;
  Operations operations_;
};

}
