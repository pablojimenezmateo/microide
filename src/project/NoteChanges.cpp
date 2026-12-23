#include "project/NoteChanges.h"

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

TrashedNote TrashNoteWithAttachments(const std::filesystem::path& note, std::span<const std::string> attachments,
                                     const TrashMover& trash) {
  TrashedNote trashed{.result = trash(note), .ops = {}, .kept_attachments = {}};
  if (!trashed.result.ok) {
    return trashed;
  }
  trashed.ops.push_back(TreeOp{.kind = TreeOp::Kind::Trash, .path = note});
  const std::filesystem::path folder = AttachmentsFolder(note.parent_path());
  for (const std::string& attachment : attachments) {
    if (trash(folder / attachment).ok) {
      trashed.ops.push_back(TreeOp{.kind = TreeOp::Kind::Trash, .path = folder / attachment});
    } else {
      trashed.kept_attachments.push_back(attachment);
    }
  }
  return trashed;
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
