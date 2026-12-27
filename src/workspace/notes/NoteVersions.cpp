#include "compare/CompareModel.h"
#include "workspace/notes/NoteVersions.h"

#include <chrono>
#include <system_error>
#include <utility>

#include "project/FileWriteGate.h"
#include "project/NoteHistory.h"
#include "project/NotesLibrary.h"
#include "util/InvokeIfSet.h"
#include "util/Parse.h"
#include "util/TextFileIO.h"
#include "workspace/WorkspaceUiText.h"
#include "workspace/notes/NotesPlaceText.h"
#include "workspace/notes/NotesWork.h"

namespace microide::workspace {

namespace notes = project::notes;

namespace {

constexpr int kMaxRestoredCopies = 99;

}

NoteVersions::NoteVersions(project::FileWriteService& writes, Inputs inputs)
    : writes_(writes), inputs_(std::move(inputs)) {}

void NoteVersions::Dispatch(std::function<std::function<void()>()> job) {
  BeginGuardedNotesWork(writes_, alive_, std::move(job));
}

std::optional<std::filesystem::path> NoteVersions::NoteOf(const std::filesystem::path& version) {
  const std::optional<std::string> owner = notes::VersionOwner(notes::NotesRoot(), version);
  if (!owner.has_value()) {
    return std::nullopt;
  }
  return notes::NotesRoot() / std::filesystem::path(*owner);
}

void NoteVersions::List(const std::filesystem::path& note, std::function<void(std::vector<Pick>)> deliver) {
  const std::filesystem::path root = notes::NotesRoot();
  const std::string relative = note.lexically_normal().lexically_relative(root.lexically_normal()).generic_string();
  Dispatch([root, relative, deliver = std::move(deliver)]() mutable {
    std::vector<Pick> picks;
    for (const notes::NoteVersion& version : notes::ListVersions(root, relative)) {
      picks.push_back(Pick{.version = version.file, .label = notes::VersionLabel(version.replaced_ns)});
    }
    return [picks = std::move(picks), deliver = std::move(deliver)]() mutable { deliver(std::move(picks)); };
  });
}

void NoteVersions::Read(const std::filesystem::path& version, std::function<void(std::optional<Texts>)> deliver) {
  const std::optional<std::filesystem::path> note = NoteOf(version);
  if (!note.has_value()) {
    deliver(std::nullopt);
    return;
  }
  Dispatch([version, note = *note, deliver = std::move(deliver)]() mutable {
    std::optional<Texts> texts;
    std::optional<CompareInput> current = ReadFileCompareInput(note, true);
    std::optional<std::string> replaced = util::ReadTextFile(version);
    if (current.has_value() && replaced.has_value()) {
      const std::optional<std::int64_t> ns = util::ParseInt64(version.stem().string());
      texts = Texts{.replaced = CompareInput{.content = compare::MakeCompareText(std::move(*replaced)),
                                             .label = note.filename().string() + std::string(kFactSeparator) +
                                                      notes::VersionLabel(ns.value_or(0)),
                                             .path = version,
                                             .editable = false},
                    .current = std::move(*current)};
    }
    return [texts = std::move(texts), deliver = std::move(deliver)]() mutable { deliver(std::move(texts)); };
  });
}

void NoteVersions::RestoreFrom(const std::filesystem::path& version, Restore how) {
  const std::optional<std::filesystem::path> note = NoteOf(version);
  if (!note.has_value()) {
    util::InvokeIfSet(inputs_.notify, NotificationService::Tone::Warning, "There is no kept version " + version.string());
    return;
  }
  const std::filesystem::path root = notes::NotesRoot();
  const std::string relative = note->lexically_relative(root).generic_string();
  Dispatch([this, how, root, relative, version, note = *note,
            &gate = inputs_.write_gate()]() -> std::function<void()> {
    const std::string name = note.stem().string();
    const auto failed = [this](std::string message) {
      return [this, message = std::move(message)]() {
        util::InvokeIfSet(inputs_.notify, NotificationService::Tone::Error, message);
      };
    };
    const std::optional<std::string> text = util::ReadTextFile(version);
    if (!text.has_value()) {
      return failed("Cannot read that version of " + QuotedNoteName(name));
    }
    if (how == Restore::AsCopy) {
      std::error_code error;
      for (int attempt = 1; attempt <= kMaxRestoredCopies; ++attempt) {
        const std::filesystem::path copy = notes::NotePath(note.parent_path(), notes::RestoredCopyName(name, attempt));
        const project::FileWriteGate::Result written = gate.WriteText(copy, *text, project::WriteExpectation::NoFile());
        if (written.ok) {
          return [this, note, copy]() { util::InvokeIfSet(inputs_.restored_copy, note, copy); };
        }
        error = written.error;
        if (error != std::errc::file_exists) {
          break;
        }
      }
      return failed("Could not restore a copy of " + QuotedNoteName(name) + ": " + util::DescribeWriteError(error));
    }
    const util::FileSignature read_as = util::StatFileSignature(note);
    const std::optional<std::string> current = util::ReadTextFile(note);
    if (!current.has_value() || !notes::KeepVersion(root, relative, *current, std::chrono::system_clock::now())) {
      return failed("Did not replace " + QuotedNoteName(name) + ": its current text could not be kept in Note History");
    }
    const project::FileWriteGate::Result written =
        gate.WriteText(note, *text, project::WriteExpectation::Seen({read_as}));
    if (!written.ok) {
      return failed("Could not replace " + QuotedNoteName(name) + ": " + util::DescribeWriteError(written.error));
    }
    return [this, note]() { util::InvokeIfSet(inputs_.replaced, note); };
  });
}

}
