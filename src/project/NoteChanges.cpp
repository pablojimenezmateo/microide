#include "project/NoteChanges.h"

#include <system_error>
#include <utility>

#include "project/NoteHistory.h"
#include "util/StringUtil.h"

namespace microide::project::notes {

using TreeOp = FileWriteGate::TreeOp;

std::string QuotedNoteName(std::string_view name) {
  std::string text = "“";
  text.append(name);
  text.append("”");
  return text;
}

std::string DescribeNoteNameRefusal(NameRefusal refusal, std::string_view name, bool folder) {
  const std::string_view noun = folder ? "folder" : "note";
  switch (refusal) {
    case NameRefusal::None:
      return {};
    case NameRefusal::Empty:
      return "Type a name for the " + std::string(noun) + ".";
    case NameRefusal::LeadingDot:
      return "A " + std::string(noun) + "'s name cannot start with a dot.";
    case NameRefusal::Slash:
      return "A " + std::string(noun) + "'s name cannot contain a slash.";
    case NameRefusal::Backslash:
      return "A " + std::string(noun) + "'s name cannot contain a backslash.";
    case NameRefusal::ControlCharacter:
      return "A " + std::string(noun) + "'s name cannot contain a control character.";
    case NameRefusal::Reserved:
      return "A folder cannot be named " + QuotedNoteName(name) + ": that name holds a folder's attachments.";
    case NameRefusal::DuplicateNote:
      return "A note named " + QuotedNoteName(name) + " already exists here.";
    case NameRefusal::DuplicateFolder:
      return "A folder named " + QuotedNoteName(name) + " already exists here.";
  }
  return {};
}

SyncedChanges ChangesOf(const NoteMove& moved) {
  SyncedChanges changes{.ops = {TreeOp{.kind = TreeOp::Kind::Rename, .path = moved.from, .new_path = moved.to}},
                        .written = {}};
  const std::filesystem::path source = AttachmentsFolder(moved.from.parent_path());
  for (const std::string& removed : moved.removed_from_source) {
    changes.ops.push_back(TreeOp{.kind = TreeOp::Kind::Delete, .path = source / removed});
  }
  const std::filesystem::path target = AttachmentsFolder(moved.to.parent_path());
  for (const std::string& copied : moved.copied_attachments) {
    changes.written.push_back(target / copied);
  }
  if (moved.rewrote_note) {
    changes.written.push_back(moved.to);
  }
  return changes;
}

void CarryHistory(const std::filesystem::path& root, const std::filesystem::path& from,
                  const std::filesystem::path& to) {
  (void)MoveHistory(root, from.lexically_relative(root).generic_string(), to.lexically_relative(root).generic_string());
}

platform::TrashedPath MovedToTrash(const std::filesystem::path& from, const platform::TrashOperationResult& result) {
  return platform::TrashedPath{.trashed = result.resulting_path, .deleted_from = from, .deleted_at = {}};
}

TrashedNote TrashNoteWithAttachments(const std::filesystem::path& note, std::span<const std::string> attachments,
                                     const TrashMover& trash) {
  TrashedNote trashed{.result = trash(note), .ops = {}, .kept_attachments = {}, .moved = {}};
  if (!trashed.result.ok) {
    return trashed;
  }
  trashed.ops.push_back(TreeOp{.kind = TreeOp::Kind::Trash, .path = note});
  trashed.moved.push_back(MovedToTrash(note, trashed.result));
  const std::filesystem::path folder = AttachmentsFolder(note.parent_path());
  for (const std::string& attachment : attachments) {
    if (const platform::TrashOperationResult result = trash(folder / attachment); result.ok) {
      trashed.ops.push_back(TreeOp{.kind = TreeOp::Kind::Trash, .path = folder / attachment});
      trashed.moved.push_back(MovedToTrash(folder / attachment, result));
    } else {
      trashed.kept_attachments.push_back(attachment);
    }
  }
  return trashed;
}

SyncedChanges EverythingIn(const std::filesystem::path& folder) {
  SyncedChanges all{.ops = {TreeOp{.kind = TreeOp::Kind::CreateDirectory, .path = folder}}, .written = {}};
  std::error_code error;
  for (std::filesystem::recursive_directory_iterator it(folder, error), end; !error && it != end; it.increment(error)) {
    if (it->is_directory(error)) {
      all.ops.push_back(TreeOp{.kind = TreeOp::Kind::CreateDirectory, .path = it->path()});
    } else {
      all.written.push_back(it->path());
    }
  }
  return all;
}

namespace {

bool IsThere(const std::filesystem::path& path) {
  std::error_code error;
  return std::filesystem::exists(std::filesystem::symlink_status(path, error));
}

}

RestoredFromTrash RestoreTrashed(std::span<const platform::TrashedPath> moved) {
  if (moved.empty() || !IsThere(moved.front().trashed)) {
    return {.refusal = "it is no longer in the trash", .changes = {}};
  }
  const platform::TrashedPath& main = moved.front();
  if (IsThere(main.deleted_from)) {
    return {.refusal = "that name is taken again", .changes = {}};
  }
  const platform::TrashOperationResult restored = platform::RestoreFromTrash(main, main.deleted_from);
  if (!restored.ok) {
    return {.refusal = restored.error_message, .changes = {}};
  }
  std::error_code error;
  RestoredFromTrash done{.refusal = {},
                         .changes = std::filesystem::is_directory(main.deleted_from, error)
                                        ? EverythingIn(main.deleted_from)
                                        : SyncedChanges{.ops = {}, .written = {main.deleted_from}}};
  for (const platform::TrashedPath& attachment : moved.subspan(1)) {
    if (!IsThere(attachment.deleted_from) && IsThere(attachment.trashed) &&
        platform::RestoreFromTrash(attachment, attachment.deleted_from).ok) {
      done.changes.written.push_back(attachment.deleted_from);
    }
  }
  return done;
}

std::vector<TreeMatch> MatchNotes(std::vector<TreeNote> tree, const std::filesystem::path& root,
                                  std::string_view query, const NoteReader& read, const std::function<bool()>& stop) {
  std::vector<TreeMatch> matches;
  std::string text;
  for (TreeNote& note : tree) {
    if (stop && stop()) {
      return {};
    }
    std::optional<std::string> line;
    if (read && read(NotePath(root, note.folder, note.name), text)) {
      line = FirstMatchingLine(text, query);
    }
    if (line.has_value() || util::FindCaseInsensitiveAscii(note.name, query) != std::string_view::npos) {
      matches.push_back(TreeMatch{.folder = std::move(note.folder),
                                  .name = std::move(note.name),
                                  .modified = note.modified,
                                  .line = std::move(line)});
    }
  }
  return matches;
}

}
