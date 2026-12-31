#include "workspace/coordinators/WorkspaceTabCoordinator.h"

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <utility>

#include "util/InvokeIfSet.h"
#include "util/TextFileIO.h"
#include "workspace/WorkspacePathUtils.h"
#include "workspace/git/MergeResultValidation.h"

namespace microide::workspace {

namespace {

editor::TextViewport::SaveTransforms SaveTransformsFor(SaveMode mode) {
  return mode == SaveMode::Autosave ? editor::TextViewport::SaveTransforms::Skip
                                    : editor::TextViewport::SaveTransforms::Apply;
}

editor::TextViewport::SaveTransforms SaveTransformsFor(const TabEntry& tab, SaveMode mode) {
  return TabIsNote(tab) ? editor::TextViewport::SaveTransforms::Skip : SaveTransformsFor(mode);
}

SaveMode PreparationModeFor(const TabEntry& tab, SaveMode mode) {
  return TabIsNote(tab) ? SaveMode::SkipTransforms : mode;
}

}

bool TabCoordinator::Save(std::size_t index, SaveMode mode) {
  return SaveGroupTab(state_.clamped_focused_group_index(), index, mode);
}

bool TabCoordinator::SaveGroupTab(std::size_t group_index, std::size_t index, SaveMode mode) {
  if (group_index >= state_.editor_groups.size()) {
    return false;
  }
  EditorGroup& group = state_.editor_groups[group_index];
  if (index >= group.open_tabs.size()) {
    return false;
  }
  TabEntry& tab = group.open_tabs[index];

  if (tab.kind == TabEntry::Kind::Compare && tab.compare.has_value()) {
    CompareTabState& compare_tab = *tab.compare;
    if (!compare_tab.right_editable || !compare_tab.right_viewport.dirty()) {
      return true;
    }
    if (mode != SaveMode::Blocking) {
      const PaneSave checked = CheckPaneSave(compare_tab.right_viewport, compare_tab.pending_format_save, mode);
      if (checked != PaneSave::Ready) {
        return checked == PaneSave::Deferred;
      }
      compare_tab.pending_format_save.Disarm();
      return BeginAsyncSave(group.open_tabs[index], compare_tab.right_viewport, mode);
    }
    const PaneSave saved =
        WritePaneViewport(compare_tab.right_viewport, compare_tab.pending_format_save, mode);
    if (saved != PaneSave::Written) {
      return saved == PaneSave::Deferred;
    }
    AfterFileSaved(compare_tab.right_viewport.path().lexically_normal());
    return true;
  }

  if (tab.kind == TabEntry::Kind::Merge && tab.merge.has_value()) {
    MergeTabState& merge_tab = *tab.merge;
    if (!merge_tab.result_viewport.dirty()) {
      return true;
    }
    if (merge_tab.external_result_stale || MergeResultChangedOnDisk(merge_tab)) {
      merge_tab.external_result_stale = true;
      merge_tab.marked_resolved = false;
      operations_.request_frame();
      return false;
    }
    if (mode != SaveMode::Blocking) {
      const PaneSave checked = CheckPaneSave(merge_tab.result_viewport, merge_tab.pending_format_save, mode);
      if (checked != PaneSave::Ready) {
        return checked == PaneSave::Deferred;
      }
      merge_tab.pending_format_save.Disarm();
      return BeginAsyncSave(group.open_tabs[index], merge_tab.result_viewport, mode);
    }
    const PaneSave saved =
        WritePaneViewport(merge_tab.result_viewport, merge_tab.pending_format_save, mode);
    if (saved != PaneSave::Written) {
      return saved == PaneSave::Deferred;
    }
    RebaselineMergeResult(merge_tab, merge_tab.result_viewport.SerializeDocumentText(merge_tab.result_line_ending));
    AfterFileSaved(merge_tab.result_viewport.path().lexically_normal());
    return true;
  }

  if (group.open_tabs[index].kind != TabEntry::Kind::Editor) {
    return false;
  }

  auto& editor_state = group.open_tabs[index].editor_state;
  if (!editor_state.has_value()) {
    return false;
  }

  if (editor_state->content_pending()) {
    return true;
  }
  if (TabIsNote(group.open_tabs[index]) && operations_.note_mutation_in_flight &&
      operations_.note_mutation_in_flight(group.open_tabs[index].path)) {
    return false;
  }
  editor::TextViewport* candidate = &editor_state->viewport;
  if (candidate->path().empty()) {
    return !candidate->dirty();
  }
  const std::filesystem::path normalized_path = candidate->path().lexically_normal();
  if (!candidate->dirty() && candidate->HasDiskSignature() &&
      candidate->DetectDiskConflict() != editor::TextViewport::DiskConflict::Vanished) {
    operations_.notify_plugin_buffer_save(normalized_path);
    return true;
  }
  if (candidate->SaveWouldOverwriteUnseenDisk()) {
    util::InvokeIfSet(operations_.request_external_change_banner, normalized_path);
    return false;
  }
  if (!RefuseIfReadOnly(normalized_path, true)) {
    if (TabIsNote(group.open_tabs[index])) {
      candidate->NoteWriteRefused();
    }
    return false;
  }
  if (operations_.prepare_editor_view_for_save) {
    const SavePreparation prepared =
        operations_.prepare_editor_view_for_save(candidate->path(), *candidate, nullptr,
                                                 PreparationModeFor(group.open_tabs[index], mode));
    if (!prepared.ok()) {
      return false;
    }
    if (prepared.deferred()) {
      editor_state->pending_format_save.Arm(prepared.deferred_run_id,
                                            candidate->content_revision());
      return true;
    }
    if (!RefuseIfChangedOnDisk(*candidate, normalized_path)) {
      return false;
    }
  }
  editor_state->pending_format_save.Disarm();
  if (mode != SaveMode::Blocking) {
    return BeginAsyncSave(group.open_tabs[index], editor_state->viewport, mode);
  }
  file_writes_.Flush();
  if (std::error_code why;
      !candidate->Save(state_.write_gate(), &why, SaveTransformsFor(group.open_tabs[index], mode))) {
    ReportRefusedWrite(candidate->path(), why);
    return false;
  }
  operations_.request_frame();
  AfterFileSaved(normalized_path);
  return true;
}

std::string TabCoordinator::NoteWriteFailureKey(const std::filesystem::path& path) {
  return "note.write-failed:" + path.lexically_normal().generic_string();
}

std::string TabCoordinator::SaveFailureMessage(const std::filesystem::path& path, std::string_view reason) {
  std::string message = "Failed to save " + (path.empty() ? std::string("file") : path.filename().string());
  if (!reason.empty()) {
    message += ": ";
    message += reason;
  }
  return message;
}

bool TabCoordinator::BeginAsyncSave(TabEntry& tab, editor::TextViewport& viewport, SaveMode mode) {
  std::optional<StartedSave>& writing = *SaveWritingOf(tab);
  const StartedSave started{
      .content_revision = viewport.content_revision(),
      .transforms = SaveTransformsFor(tab, mode),
      .path = viewport.path(),
  };
  if (viewport.save_in_flight() && writing == started) {
    return true;
  }
  std::optional<editor::TextViewport::PreparedSave> prepared = viewport.PrepareSave(started.transforms);
  if (!prepared.has_value()) {
    if (operations_.notify_save_failed) {
      operations_.notify_save_failed(viewport.path(), util::DescribeWriteError(std::error_code{}));
    }
    return false;
  }
  viewport.NoteSaveInFlight();
  writing = started;
  const std::uint64_t tab_id = EnsureTabStableId(tab);
  file_writes_.Begin([this, tab_id, prepared = std::move(*prepared),
                      &gate = state_.write_gate()]() -> project::FileWriteService::Continuation {
    auto written =
        std::make_shared<editor::TextViewport::WrittenSave>(editor::TextViewport::WritePreparedSave(prepared, gate));
    return [this, tab_id, prepared, written] { FinishAsyncSave(tab_id, prepared, std::move(*written)); };
  });
  return true;
}

void TabCoordinator::ReportRefusedWrite(const std::filesystem::path& path, const std::error_code& why) const {
  if (why == project::ChangedUnseenError()) {
    util::InvokeIfSet(operations_.request_external_change_banner, path.lexically_normal());
    return;
  }
  util::InvokeIfSet(operations_.notify_save_failed, path, util::DescribeWriteError(why));
}

void TabCoordinator::FinishAsyncSave(std::uint64_t tab_id, const editor::TextViewport::PreparedSave& prepared,
                                     editor::TextViewport::WrittenSave written) {
  const bool wrote = written.result.ok;
  editor::TextViewport* viewport = nullptr;
  MergeTabState* merge_tab = nullptr;
  for (EditorGroup& group : state_.editor_groups) {
    for (TabEntry& tab : group.open_tabs) {
      if (std::optional<StartedSave>* writing = tab.stable_id == tab_id ? SaveWritingOf(tab) : nullptr;
          writing != nullptr && writing->has_value() && (*writing)->content_revision == prepared.content_revision) {
        writing->reset();
      }
      if (tab.stable_id == tab_id && tab.kind == TabEntry::Kind::Merge && tab.merge.has_value()) {
        merge_tab = &*tab.merge;
      }
      if (editor::TextViewport* view = tab.stable_id == tab_id ? SavedViewOf(tab) : LoadedBufferViewOf(tab);
          view != nullptr && view->HoldsDocument(prepared.document) && (viewport == nullptr || tab.stable_id == tab_id)) {
        viewport = view;
      }
    }
  }
  if (!wrote) {
    const std::string reason = util::DescribeWriteError(written.result.error);
    landed_save_failures_.push_back(SaveFailureMessage(prepared.path, reason));
    const bool note_already_failed =
        viewport != nullptr && viewport->last_write_failed() && project::notes::IsNote(prepared.path);
    if (viewport == nullptr) {
      util::InvokeIfSet(operations_.notify_save_failed, prepared.path, reason);
    } else if (!note_already_failed) {
      ReportRefusedWrite(prepared.path, written.result.error);
    }
  }
  if (merge_tab != nullptr && wrote) {
    RebaselineMergeResult(*merge_tab, editor::TextViewport::SavedText(prepared, written));
  }
  bool applied = false;
  if (viewport != nullptr) {
    viewport->NoteSaveLanded();
    const util::FileSignature signature = written.result.signature;
    const bool recovers_a_note = wrote && viewport->last_write_failed() && project::notes::IsNote(prepared.path);
    applied = viewport->ApplyWrittenSave(prepared, std::move(written));
    if (recovers_a_note) {
      util::InvokeIfSet(operations_.note_write_recovered, prepared.path);
    }
    operations_.request_frame();
    if (applied) {
      const std::filesystem::path normalized_path = prepared.path.lexically_normal();
      AfterFileSaved(normalized_path);
      if (!viewport->save_in_flight() && !util::StatFileSignature(prepared.path).SameStatAs(signature)) {
        util::InvokeIfSet(operations_.recheck_disk_after_save, normalized_path);
      }
    }
  }
  if (merge_tab != nullptr && wrote && !applied) {
    SyncMergeResultDirtyWithBaseline(*merge_tab);
    AfterFileSaved(prepared.path.lexically_normal());
    operations_.request_frame();
  }
  util::InvokeIfSet(operations_.settle_save, tab_id, wrote && (applied || merge_tab != nullptr));
}

TabCoordinator::PaneSave TabCoordinator::CheckPaneSave(
    editor::TextViewport& viewport, editor::AsyncBufferWork& pending_format_save, SaveMode mode) {
  const std::filesystem::path normalized_path = viewport.path().lexically_normal();
  if (viewport.SaveWouldOverwriteUnseenDisk()) {
    util::InvokeIfSet(operations_.request_external_change_banner, normalized_path);
    return PaneSave::Refused;
  }
  if (operations_.prepare_editor_view_for_save) {
    const SavePreparation prepared =
        operations_.prepare_editor_view_for_save(viewport.path(), viewport, nullptr, mode);
    if (prepared.deferred()) {
      pending_format_save.Arm(prepared.deferred_run_id, viewport.content_revision());
      return PaneSave::Deferred;
    }
    if (!prepared.ok()) {
      return PaneSave::Refused;
    }
  }
  if (!RefuseIfChangedOnDisk(viewport, normalized_path) ||
      !RefuseIfReadOnly(normalized_path, false)) {
    return PaneSave::Refused;
  }
  return PaneSave::Ready;
}

TabCoordinator::PaneSave TabCoordinator::WritePaneViewport(
    editor::TextViewport& viewport, editor::AsyncBufferWork& pending_format_save, SaveMode mode) {
  if (const PaneSave checked = CheckPaneSave(viewport, pending_format_save, mode); checked != PaneSave::Ready) {
    return checked;
  }
  file_writes_.Flush();
  if (std::error_code why; !viewport.Save(state_.write_gate(), &why, SaveTransformsFor(mode))) {
    ReportRefusedWrite(viewport.path(), why);
    return PaneSave::Refused;
  }
  return PaneSave::Written;
}

void TabCoordinator::AfterFileSaved(const std::filesystem::path& normalized_path) {
  operations_.invalidate_editor_blame_path(normalized_path);
  operations_.notify_plugin_buffer_save(normalized_path);
  state_.directory_tree.Refresh();
  util::InvokeIfSet(operations_.request_automatic_git_sidebar_refresh);
}

}
