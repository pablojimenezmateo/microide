#include "workspace/services/RemoteHostActivityRows.h"
#include "workspace/services/RemoteHostService.h"
#include "workspace/WorkspaceProjectPresentation.h"
#include "workspace/services/NoteReminderService.h"
#include "workspace/services/NotesSyncService.h"
#include "workspace/services/NotesService.h"
#include "workspace/services/PromptSurfaceService.h"
#include "workspace/coordinators/WorkspacePathMutationCoordinator.h"
#include "workspace/coordinators/WorkspaceSidebarMouseCoordinator.h"
#include "workspace/actions/WorkspaceActionCoordinator.h"
#include "workspace/services/AgentStatusService.h"
#include "workspace/render/SidebarDockPaint.h"
#include "workspace/shell/WorkspaceShell.h"

#include "workspace/SidebarMetrics.h"
#include "workspace/UiMetrics.h"

#include "workspace/git/GitSidebarHeaderLayout.h"
#include "workspace/ProjectSearchPanelLayout.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "workspace/render/SidebarListPaint.h"
#include "workspace/render/WorkspaceShellRenderPrimitives.h"
#include "workspace/git/GitSidebarCommandCenter.h"
#include "workspace/git/WorkspaceGitSidebarPresentation.h"
#include "workspace/persistence/WorkspacePersistenceCoordinator.h"
#include "workspace/SidebarRail.h"
#include "workspace/registries/WorkspaceSidebarRegistry.h"
#include "workspace/coordinators/WorkspaceSidebarCoordinator.h"

namespace microide::workspace {

namespace {


constexpr float kGitSidebarListGap = ui::kGapM;
constexpr float kGitSidebarHeaderMenuButtonSize = 16.0f;

}

std::optional<SDL_FRect> WorkspaceShell::GitSidebarOutgoingBaseButtonRect(
    const SDL_FRect& sidebar_rect) const {
  const auto& lines = BuildGitSidebarLines();
  const auto list_layout = ComputeGitSidebarListLayout(sidebar_rect, lines.size());
  for (std::size_t i = 0; i < lines.size(); ++i) {
    const auto& line = lines[i];
    if (line.kind != GitSidebarLine::Kind::Header ||
        line.section != GitSidebarEntry::Section::Outgoing) {
      continue;
    }

    const int visible_row = static_cast<int>(i) - list_layout.scroll_row;
    if (visible_row < 0 || visible_row >= list_layout.visible_rows) {
      return std::nullopt;
    }

    const SDL_FRect row_rect = ScrollableListRowRect(list_layout, visible_row);
    const float size = std::min(kGitSidebarHeaderMenuButtonSize, row_rect.h - 2.0f);
    return MakeRect(row_rect.x + row_rect.w - size - 4.0f, row_rect.y + (row_rect.h - size) * 0.5f,
                    size, size);
  }
  return std::nullopt;
}

std::vector<std::string> WorkspaceShell::GitSidebarSummaryLines() const {
  std::vector<std::string> lines;

  const GitSidebarViewModel& view_model =
      workspace::CachedGitSidebarPresentation(context_.current_project_state.sidebar.git,
                                              context_.current_project_state.root)
          .view_model;
  lines.insert(lines.end(), view_model.summary_lines.begin(), view_model.summary_lines.end());
  if (!view_model.workflow_summary_line.empty()) {
    lines.push_back(view_model.workflow_summary_line);
  }
  if (!view_model.commit_summary_line.empty()) {
    lines.push_back(view_model.commit_summary_line);
  }
  if (std::string selection =
          BuildGitSidebarSelectionLines(context_.current_project_state.sidebar.git, view_model.commit_ready).summary;
      !selection.empty()) {
    lines.push_back(std::move(selection));
  }
  return lines;
}

float WorkspaceShell::GitSidebarSummaryHeight() const {
  const GitSidebarViewModel& view_model =
      workspace::CachedGitSidebarPresentation(context_.current_project_state.sidebar.git,
                                              context_.current_project_state.root)
          .view_model;

  return static_cast<float>(view_model.summary_lines.size()) * git_sidebar_header::kSummaryLineHeight;
}

git_sidebar_header::ChangesHeader WorkspaceShell::GitChangesHeader(const SDL_FRect& sidebar_rect) const {
  return git_sidebar_header::LayOutChangesHeader(sidebar_rect, context_.current_project_state.sidebar.git.repo_available);
}

std::optional<git_sidebar_header::SectionActionRow> WorkspaceShell::GitSectionActionsOnScreen(
    const SDL_FRect& sidebar_rect) const {
  const auto& lines = BuildGitSidebarLines();
  const std::optional<std::size_t> line = GitSectionActionLine(lines);
  if (!line.has_value()) {
    return std::nullopt;
  }
  const auto list_layout = ComputeGitSidebarListLayout(sidebar_rect, lines.size());
  const int visible_row = static_cast<int>(*line) - list_layout.scroll_row;
  if (visible_row < 0 || visible_row >= list_layout.visible_rows) {
    return std::nullopt;
  }
  const SDL_FRect row = ScrollableListRowRect(list_layout, visible_row);
  return git_sidebar_header::SectionActionRow{.section = lines[*line].section,
                             .row = row,
                             .actions = git_sidebar_header::LayOutSectionActions(row)};
}

float WorkspaceShell::GitSidebarListTop(const SDL_FRect& sidebar_rect) const {
  const float summary_height = GitSidebarSummaryHeight();
  const float commit_height = GitSidebarCommitWorkflowHeight(sidebar_rect);
  return GitChangesHeader(sidebar_rect).bottom + summary_height +
         (summary_height > 0.0f ? kGitSidebarListGap * 0.5f : 0.0f) + commit_height +
         (commit_height > 0.0f ? kGitSidebarListGap : 0.0f);
}

ScrollableListLayout WorkspaceShell::ComputeProjectSearchSidebarListLayout(
    const SDL_FRect& sidebar_rect,
    std::size_t line_count) const {
  return ComputeScrollableListLayout(sidebar_rect, sidebar_rect.y + project_search_panel::ResultsTop(
                                         ProjectSearchScopeExpanded()),
                                     line_count, context_.current_project_state.sidebar.scroll_row, kSidebarRowInset,
                                     ui::kRowHeight, ui::kRowHeight - 2.0f);
}

ScrollableListLayout WorkspaceShell::ComputeGitSidebarListLayout(const SDL_FRect& sidebar_rect,
                                                                 std::size_t line_count) const {
  return ComputeScrollableListLayout(sidebar_rect, GitSidebarListTop(sidebar_rect), line_count,
                                     context_.current_project_state.sidebar.scroll_row, kSidebarRowInset, ui::kRowHeight,
                                     ui::kRowHeight - 2.0f, 0.0f, 0.0f, true);
}

ScrollableListLayout WorkspaceShell::ComputeTreeSidebarListLayout(const SDL_FRect& sidebar_rect,
                                                                  std::size_t line_count) const {
  return ComputeScrollableListLayout(sidebar_rect, sidebar_rect.y + ui::kHeaderHeight + ui::kGapS,
                                     line_count, context_.current_project_state.sidebar.scroll_row, kSidebarRowInset,
                                     ui::kRowHeight, ui::kRowHeight - 2.0f);
}

ScrollableListLayout WorkspaceShell::ComputeProblemsSidebarListLayout(
    const SDL_FRect& sidebar_rect,
    std::size_t item_count) const {
  const auto& wrap = context_.current_project_state.sidebar.problems.wrap;
  const bool wrapped = wrap != nullptr && wrap->item_first_line.size() == item_count + 1;
  ScrollableListLayout list = ComputeScrollableListLayout(
      sidebar_rect, SidebarListTop(sidebar_rect), wrapped ? wrap->lines.size() : item_count,
      context_.current_project_state.sidebar.scroll_row, kSidebarRowInset, ui::kRowHeight, ui::kRowHeight - 2.0f);
  if (wrapped) {
    list.wrap = wrap;
  }
  return list;
}

ScrollableListLayout WorkspaceShell::ComputeTestsSidebarListLayout(const SDL_FRect& sidebar_rect,
                                                                   std::size_t line_count) const {
  return ComputeScrollableListLayout(sidebar_rect, SidebarListTop(sidebar_rect),
                                     line_count, context_.current_project_state.sidebar.scroll_row,
                                     kSidebarRowInset, ui::kRowHeight, ui::kRowHeight - 2.0f);
}

ScrollableListLayout WorkspaceShell::ComputePluginSidebarListLayout(const SDL_FRect& sidebar_rect,
                                                                    std::size_t item_count) const {
  const float top = NotesFilterShown(ActiveSidebarMode(), !context_.current_project_state.root.empty())
                        ? NotesListTop(sidebar_rect)
                        : SidebarListTop(sidebar_rect);
  const auto& wrap = context_.current_project_state.sidebar.plugin.wrap;
  const bool wrapped = wrap != nullptr && wrap->item_first_line.size() == item_count + 1;
  ScrollableListLayout list =
      ComputeScrollableListLayout(sidebar_rect, top, wrapped ? wrap->lines.size() : item_count,
                                  context_.current_project_state.sidebar.scroll_row, kSidebarRowInset, ui::kRowHeight,
                                  ui::kRowHeight - 2.0f);
  if (wrapped) {
    list.wrap = wrap;
  }
  return list;
}

PanelHeader WorkspaceShell::SidebarPanelHeader(const WorkspaceLayout& layout) const {
  const ProjectWorkspaceState& state = context_.current_project_state;
  if (!state.sidebar.visible) {
    return PanelHeader{};
  }
  return LayOutPanelHeader(ActiveSidebarMode(), layout.sidebar, state.directory_tree.CanCollapseAll(),
                           SidebarShowsDetail(state.sidebar), state.sidebar.git.repo_available);
}

std::optional<SDL_FRect> WorkspaceShell::SidebarDockControlAt(const WorkspaceLayout& layout, float x, float y) const {
  if (!Contains(layout.sidebar_dock, x, y)) {
    return std::nullopt;
  }
  if (const SDL_FRect line = SidebarDockLineRect(layout.sidebar_dock); Contains(line, x, y)) {
    return line;
  }
  const LiveDockState& dock = context_.live_dock;
  if (!LiveDockService::Expanded(context_) || dock.rows == nullptr) {
    return std::nullopt;
  }
  const ScrollableListLayout list = SidebarDockList(layout.sidebar_dock, dock.wrap, dock.scroll_row);
  const std::optional<std::size_t> index = ScrollableListItemAt(list, x, y, dock.rows->size());
  return index.has_value() ? std::optional<SDL_FRect>(ScrollableListItemRect(list, *index)) : std::nullopt;
}

void WorkspaceShell::RefreshDockHostRows() {
  LiveDockState& dock = context_.live_dock;
  dock.host_rows = glue_->remote_host_service != nullptr ? glue_->remote_host_service->DockHostRows()
                                                         : std::vector<plugin::PluginHost::SidebarItem>{};
  ++dock.host_revision;
}

bool WorkspaceShell::ClickSidebarDock(const WorkspaceLayout& layout, float x, float y) {
  if (MakeSidebarMouseCoordinator().BeginDockScrollbarDrag(layout, x, y)) {
    RequestPreparedFrame();
    return true;
  }
  if (Contains(SidebarDockLineRect(layout.sidebar_dock), x, y)) {
    return ActionCoordinator(MakeActionContext()).Execute(ActionId::DockToggle, {}, ActionSource::Shortcut);
  }
  const LiveDockState& dock = context_.live_dock;
  if (!LiveDockService::Expanded(context_) || dock.rows == nullptr) {
    return true;
  }
  const std::shared_ptr<const std::vector<plugin::PluginHost::SidebarItem>> rows = dock.rows;
  const ScrollableListLayout list = SidebarDockList(layout.sidebar_dock, dock.wrap, dock.scroll_row);
  const std::optional<std::size_t> index = ScrollableListItemAt(list, x, y, rows->size());
  if (!index.has_value()) {
    return true;
  }
  const plugin::PluginHost::SidebarItem& item = (*rows)[*index];
  if (item.collapsible) {
    AgentStatusService(context_).ToggleGroup(item.id);
    LiveDockService(context_).Invalidate();
    RequestPreparedFrame();
    return true;
  }
  if (item.id == kDockSummaryRowId) {
    return ActionCoordinator(MakeActionContext()).Execute(ActionId::SidebarShow, {"host"}, ActionSource::Shortcut);
  }
  const std::string_view target = AgentStatusService::RowTarget(item.id);
  return target.empty() ||
         ActionCoordinator(MakeActionContext()).Execute(ActionId::AgentsFocus, {std::string(target)}, ActionSource::Shortcut);
}

SidebarRailLayout WorkspaceShell::SidebarRail(const WorkspaceLayout& layout) const {
  const ProjectWorkspaceState& state = context_.current_project_state;
  if (!state.sidebar.visible) {
    return SidebarRailLayout{};
  }
  return ComputeSidebarRail(layout.sidebar_rail,
                            RailSidebarViews(plugin_runtime_.Host(), context_.hidden_rail_places, state.sidebar.view_id),
                            state.sidebar.view_id, layout.sidebar_floats && LiveDockService::Present(context_));
}

const std::vector<GitSidebarLine>& WorkspaceShell::BuildGitSidebarLines() const {
  return workspace::CachedGitSidebarPresentation(context_.current_project_state.sidebar.git,
                                                 context_.current_project_state.root)
      .lines;
}

bool WorkspaceShell::ToggleGitSidebarDirectoryCollapsed(const std::string& tree_node_key) {
  if (tree_node_key.empty()) {
    return false;
  }
  auto& git = context_.current_project_state.sidebar.git;
  auto& collapsed = git.collapsed_directory_keys;
  const auto it = collapsed.find(tree_node_key);
  if (it == collapsed.end()) {
    collapsed.insert(tree_node_key);
  } else {
    collapsed.erase(it);
  }

  if (git.selected_index < git.entries.size()) {
    const std::vector<GitSidebarLine>& lines = BuildGitSidebarLines();
    if (!FindSelectedGitSidebarLineIndex(lines, git.selected_index).has_value()) {
      std::optional<std::size_t> nearest;
      for (const GitSidebarLine& line : lines) {
        if (line.kind == GitSidebarLine::Kind::Entry && line.entry_index >= 0) {
          const auto candidate = static_cast<std::size_t>(line.entry_index);
          if (candidate >= git.selected_index) {
            nearest = candidate;
            break;
          }
          nearest = candidate;
        }
      }
      if (nearest.has_value()) {
        git.selected_index = *nearest;
      }
    }
  }
  RequestPreparedFrame();
  return true;
}

std::optional<std::size_t> WorkspaceShell::SelectedGitSidebarLineIndex() const {
  if (context_.current_project_state.sidebar.git.selected_index >= context_.current_project_state.sidebar.git.entries.size()) {
    return std::nullopt;
  }

  return FindSelectedGitSidebarLineIndex(BuildGitSidebarLines(),
                                         context_.current_project_state.sidebar.git.selected_index);
}

void WorkspaceShell::SetGitOutgoingBaseChoice(OutgoingBaseChoice choice) {
  context_.current_project_state.sidebar.git.outgoing_base_choice = std::move(choice);
  MakePersistenceCoordinator().SaveSessionState();
  RequestGitSidebarRefresh(GitSidebarRefreshScope::Full);
  ConsumeGitSidebarRefresh();
}

namespace {

editor::TextViewport* OpenViewOfDocumentIn(editor::TextViewport* active, std::span<EditorGroup> groups,
                                           const void* document, const std::filesystem::path& folder_path) {
  const auto matches = [document, folder = folder_path.lexically_normal()](const editor::TextViewport* viewport) {
    return viewport != nullptr && viewport->document_identity() == document &&
           viewport->path().parent_path().lexically_normal() == folder;
  };
  if (matches(active)) {
    return active;
  }
  for (EditorGroup& group : groups) {
    for (TabEntry& tab : group.open_tabs) {
      if (tab.editor_state.has_value() && matches(&tab.editor_state->viewport)) {
        return &tab.editor_state->viewport;
      }
    }
  }
  return nullptr;
}

std::vector<OpenNoteSnapshot> SnapshotOpenNotes(std::span<const EditorGroup> groups,
                                                const std::function<bool(const std::filesystem::path&)>& wanted) {
  std::vector<OpenNoteSnapshot> texts;
  for (const EditorGroup& group : groups) {
    for (const TabEntry& tab : group.open_tabs) {
      if (!tab.editor_state.has_value() || tab.editor_state->content_pending() ||
          !wanted(tab.editor_state->viewport.path())) {
        continue;
      }
      const editor::TextViewport& viewport = tab.editor_state->viewport;
      texts.push_back(OpenNoteSnapshot{.path = viewport.path(),
                                       .serialize = [snapshot = viewport.SnapshotText()]() { return snapshot.Serialize(); }});
    }
  }
  return texts;
}

}

namespace {

NotesSyncRows::Operations NotesSyncRowOperations(std::function<NotesSyncService&()> sync,
                                                 std::function<void(const NotificationAction& action)> run_action) {
  return {.line = [sync]() -> std::optional<NotesSyncLine> {
            std::optional<NotesSyncService::Line> line = sync().StatusLine();
            if (!line.has_value()) {
              return std::nullopt;
            }
            using Status = plugin::PluginHost::SidebarItem::Status;
            using State = NotesSyncService::Link::State;
            const Status status = line->state == State::Synced    ? Status::Done
                                  : line->state == State::Syncing ? Status::Working
                                  : line->state == State::Offline ? Status::Idle
                                                                  : Status::Error;
            return NotesSyncLine{.text = std::move(line->text), .status = status};
          },
          .problems = [sync]() -> const std::vector<NotesSyncProblem>& { return sync().Problems(); },
          .opened = [sync]() { sync().ProblemRowsOpened(); },
          .run_action = std::move(run_action),
          .sync_now = [sync]() { sync().SyncNow(); }};
}

}

NotesService& WorkspaceShell::MakeNotesService() {
  if (glue_->notes_service != nullptr) {
    return *glue_->notes_service;
  }
  NotesService::Io notes_io = NotesService::LocalIo();
  glue_->notes_service = std::make_unique<NotesService>(
      file_io_.writes, file_io_.reads, NotesService::Services{.prompt_surfaces = MakePromptSurfaceService()},
      NotesService::Operations{
          .project_root = [this]() -> const std::filesystem::path& { return context_.current_project_state.root; },
          .tree = [this]() -> NotesTreeState& { return context_.current_project_state.sidebar.notes; },
          .open_note_document = [this](const std::filesystem::path& note) -> const void* {
            const editor::TextViewport* viewport =
                OpenEditorViewOfPath(context_.current_project_state.editor_groups, note.lexically_normal());
            return viewport != nullptr ? viewport->document_identity() : nullptr;
          },
          .insert_into_note =
              [this](const void* document, const std::filesystem::path& folder_path, std::string_view text) {
                editor::TextViewport* target = OpenViewOfDocumentIn(
                    ActiveEditorViewport(), context_.current_project_state.editor_groups, document, folder_path);
                if (target == nullptr) {
                  return false;
                }
                target->ClearSecondaryCarets();
                target->ClearSelection();
                target->InsertLiteralText(text);
                RequestPreparedFrame();
                return true;
              },
          .open_note_texts =
              [this](const std::function<bool(const std::filesystem::path&)>& wanted) {
                return SnapshotOpenNotes(context_.current_project_state.editor_groups, wanted);
              },
          .unsaved_note_writes =
              [this](const std::function<bool(const std::filesystem::path&)>& wanted) {
                std::vector<NotesService::UnsavedNoteWrite> writes;
                std::vector<const void*> documents;
                for (EditorGroup& group : context_.current_project_state.editor_groups) {
                  for (TabEntry& tab : group.open_tabs) {
                    if (!tab.editor_state.has_value() || tab.editor_state->content_pending()) {
                      continue;
                    }
                    editor::TextViewport& viewport = tab.editor_state->viewport;
                    if (!viewport.dirty() || !wanted(viewport.path()) ||
                        std::ranges::find(documents, viewport.document_identity()) != documents.end()) {
                      continue;
                    }
                    std::optional<editor::TextViewport::PreparedSave> prepared =
                        viewport.PrepareSave(editor::TextViewport::SaveTransforms::Skip);
                    if (!prepared.has_value()) {
                      continue;
                    }
                    documents.push_back(viewport.document_identity());
                    viewport.NoteSaveInFlight();
                    auto written = std::make_shared<editor::TextViewport::WrittenSave>();
                    writes.push_back(NotesService::UnsavedNoteWrite{
                        .path = viewport.path(),
                        .write =
                            [prepared = *prepared, written, &gate = context_.current_project_state.write_gate()](
                                std::error_code* error) {
                              *written = editor::TextViewport::WritePreparedSave(prepared, gate);
                              if (!written->result.ok && error != nullptr) {
                                *error = written->result.error;
                              }
                              return written->result.ok;
                            },
                        .land = [this, tab_id = EnsureTabStableId(tab), prepared = *prepared,
                                 written]() { MakeTabCoordinator().FinishAsyncSave(tab_id, prepared, std::move(*written)); }});
                  }
                }
                return writes;
              },
          .open_note =
              [this](const std::filesystem::path& note, KeyboardAfterOpen keyboard) {
                OpenFile(note);
                if (keyboard == KeyboardAfterOpen::StaysInPlace) {
                  const std::optional<WorkspaceLayout> layout = CurrentWorkspaceLayout();
                  context_.current_project_state.surface.focus = FocusAfterASidebarClickOpens(
                      context_.current_project_state, layout.has_value() && layout->sidebar_floats);
                } else {
                  context_.current_project_state.surface.focus = FocusTarget::Editor;
                }
              },
          .place_caret_at_end =
              [this](const std::filesystem::path& note) {
                editor::TextViewport* viewport = ActiveEditorViewport();
                if (viewport != nullptr && util::SameAsNormalizedPath(viewport->path(), note) &&
                    viewport->line_count() > 0) {
                  viewport->JumpCursorTo(viewport->line_count() - 1, std::numeric_limits<std::size_t>::max());
                }
              },
          .follow_rename =
              [this](const std::filesystem::path& from, const std::filesystem::path& to) {
                glue_->note_reminders->FollowRename(from, to);
                EditorTabService& editor_tabs = MakeEditorTabService();
                PromptSurfaceService& prompt_surfaces = MakePromptSurfaceService();
                MakePathMutationCoordinator(editor_tabs, prompt_surfaces).ReconcileAfterExternalRename(from, to);
              },
          .close_deleted =
              [this](const std::filesystem::path& path) {
                std::vector<project::notes::ReminderFile> forgotten = glue_->note_reminders->Forget(path);
                EditorTabService& editor_tabs = MakeEditorTabService();
                PromptSurfaceService& prompt_surfaces = MakePromptSurfaceService();
                MakePathMutationCoordinator(editor_tabs, prompt_surfaces).ReconcileAfterExternalDelete(path);
                return forgotten;
              },
          .restore_reminders =
              [this](std::vector<project::notes::ReminderFile> reminders) {
                glue_->note_reminders->PutBack(std::move(reminders));
              },
          .rewrite_links =
              [this](const std::filesystem::path& note,
                     std::span<const std::pair<std::string, std::string>> renamed_attachments) {
                editor::TextViewport* viewport =
                    OpenEditorViewOfPath(context_.current_project_state.editor_groups, note.lexically_normal());
                if (viewport == nullptr) {
                  return;
                }
                viewport->BeginUndoGroup();
                for (std::size_t line = 0; line < viewport->line_count(); ++line) {
                  const std::string_view text = viewport->lines().LineView(line);
                  std::string rewritten = project::notes::RewriteAttachmentLinks(text, renamed_attachments);
                  if (rewritten != text) {
                    std::vector<std::string> replacement;
                    replacement.push_back(std::move(rewritten));
                    (void)viewport->ReplaceLines(line, line + 1, std::move(replacement));
                  }
                }
                viewport->EndUndoGroup();
                RequestPreparedFrame();
              },
          .notify = [this](NotificationService::Request request) { Notify(std::move(request)); },
          .listing_changed =
              [this](std::string_view select_row) {
                if (ActiveSidebarMode() == SidebarMode::Notes) {
                  MakeSidebarService().RefreshHostView(select_row);
                }
                RequestPreparedFrame();
              },
          .reminder_mark = [this](const std::filesystem::path& note) -> std::optional<NoteReminderMark> {
            using Mark = plugin::PluginHost::SidebarItem::Mark;
            const NoteReminderService::Reminder* reminder = glue_->note_reminders->Find(note);
            if (reminder == nullptr) {
              return glue_->notes_sync->WantsAttention(note)
                         ? std::optional(NoteReminderMark{.mark = Mark::Attention})
                         : std::nullopt;
            }
            return NoteReminderMark{
                .mark = reminder->unseen ? Mark::Attention : Mark::Reminder,
                .label = reminder->due != 0
                             ? project::notes::ReminderLabel({.due = reminder->due, .repeat = reminder->repeat},
                                                             glue_->note_reminders->Now())
                             : std::string()};
          },
          .reload_note =
              [this](const std::filesystem::path& note) {
                project::ProjectChangeBatch batch;
                batch.file_changes.push_back(project::ProjectFileChange{
                    .kind = project::ProjectFileChangeKind::Modified, .absolute_path = note});
                ApplyProjectChangeBatch(batch);
              },
          .write_gate = [this]() -> project::FileWriteGate& { return MakeRemoteHostService().LocalProjectWriteGate(); },
          .sync_wrote = [this](const std::filesystem::path& path) { glue_->notes_sync->Wrote(path); },
          .sync_tree_ops = [this](std::vector<project::FileWriteGate::TreeOp> ops) { glue_->notes_sync->Applied(ops); },
          .sync_rows = NotesSyncRowOperations(
              [this]() -> NotesSyncService& { return *glue_->notes_sync; },
              [this](const NotificationAction& action) {
                (void)ActionCoordinator(MakeActionContext()).Execute(action.id, action.args, ActionSource::Shortcut);
              }),
          .sync_rescan = [this]() { glue_->notes_sync->Rescan(); },
          .sync_expect = [this](std::vector<std::filesystem::path> paths) {
            glue_->notes_sync->ExpectChanges(std::move(paths));
          },
          .mutation_ended = [this](std::vector<std::filesystem::path> paths) {
            MakeEditorTabService().WriteModifiedNotesUnder(paths);
            glue_->notes_sync->SettleChanges(std::move(paths));
          },
      },
      std::move(notes_io));
  return *glue_->notes_service;
}

}
