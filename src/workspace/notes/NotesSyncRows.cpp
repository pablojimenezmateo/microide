#include "workspace/notes/NotesSyncRows.h"

#include <string_view>
#include <utility>

#include "util/InvokeIfSet.h"

namespace microide::workspace {

using SidebarItem = plugin::PluginHost::SidebarItem;

void AppendNotesSyncRows(std::vector<SidebarItem>& rows, NotesSyncLine line,
                         const std::vector<NotesSyncProblem>& problems, bool open) {
  rows.push_back(SidebarItem{.label = std::move(line.text),
                             .id = std::string(kNotesSyncLineRowId),
                             .collapsible = !problems.empty(),
                             .collapsed = !open,
                             .status = line.status});
  if (!open) {
    return;
  }
  for (const NotesSyncProblem& problem : problems) {
    const bool failed = ToneOf(problem.kind) == NotificationService::Tone::Error;
    rows.push_back(SidebarItem{.label = problem.message,
                               .id = NotesSyncProblemRowId(problem),
                               .depth = 1,
                               .status = failed ? SidebarItem::Status::Error : SidebarItem::Status::Blocked});
  }
}

NotesSyncRows::NotesSyncRows(Operations operations, std::function<NotesTreeState*()> place)
    : operations_(std::move(operations)), place_(std::move(place)) {}

std::optional<NotesSyncLine> NotesSyncRows::Line() const {
  return operations_.line ? operations_.line() : std::nullopt;
}

bool NotesSyncRows::Works() const {
  const std::optional<NotesSyncLine> line = Line();
  return line.has_value() && line->status == SidebarItem::Status::Working;
}

bool NotesSyncRows::Open() const {
  const NotesTreeState* place = place_();
  return place != nullptr && place->sync_problems_open;
}

void NotesSyncRows::SetOpen(bool open) {
  if (NotesTreeState* place = place_()) {
    place->sync_problems_open = open;
  }
  if (open) {
    util::InvokeIfSet(operations_.opened);
  }
}

void NotesSyncRows::Append(std::vector<SidebarItem>& rows) const {
  std::optional<NotesSyncLine> line = Line();
  if (!line.has_value()) {
    return;
  }
  static const std::vector<NotesSyncProblem> kNone;
  AppendNotesSyncRows(rows, std::move(*line), operations_.problems ? operations_.problems() : kNone, Open());
}

bool NotesSyncRows::Activate(const SidebarItem& row) {
  if (row.id == kNotesSyncLineRowId && !row.collapsible) {
    util::InvokeIfSet(operations_.sync_now);
    return true;
  }
  const std::optional<NotesSyncProblem> problem = NotesSyncProblemOfRow(row.id);
  if (!problem.has_value()) {
    return false;
  }
  if (const std::optional<NotificationAction> action = HarmlessActionOf(*problem)) {
    util::InvokeIfSet(operations_.run_action, *action);
  }
  return true;
}

bool NotesSyncRows::Toggle(const SidebarItem& row) {
  if (row.id != kNotesSyncLineRowId || !row.collapsible) {
    return false;
  }
  SetOpen(!Open());
  return true;
}

}
