#include "mobile/NoteRewrite.h"

#include <utility>

#include "util/TextFileIO.h"

namespace microide::mobile {

namespace {

constexpr int kMaxAttempts = 10;

struct SeenNote {
  std::optional<std::string> text;
  util::FileSignature signature;

  [[nodiscard]] bool Unreadable() const { return !text.has_value() && (signature.exists || signature.error); }
  [[nodiscard]] project::WriteExpectation Expectation() const {
    return text.has_value() ? project::WriteExpectation::Seen({signature}) : project::WriteExpectation::NoFile();
  }
};

SeenNote ReadNote(const std::filesystem::path& note) {
  SeenNote seen{.text = {}, .signature = util::StatFileSignature(note)};
  seen.text = util::ReadTextFile(note);
  if (seen.text.has_value()) {
    seen.signature.has_content_hash = true;
    seen.signature.content_hash = util::QuickContentHash(*seen.text);
  }
  return seen;
}

bool ChangedMeanwhile(const std::error_code& error) {
  return error == project::ChangedUnseenError() || error == std::errc::file_exists;
}

}

NoteRewrite RewriteNote(project::FileWriteGate& gate, const std::filesystem::path& note, const NoteEdit& edit) {
  NoteRewrite result;
  for (int attempt = 0; attempt < kMaxAttempts; ++attempt) {
    const SeenNote seen = ReadNote(note);
    if (seen.Unreadable()) {
      result.outcome = NoteRewrite::Outcome::Unreadable;
      return result;
    }
    std::optional<std::string> text = edit(seen.text);
    if (!text.has_value()) {
      result.outcome = NoteRewrite::Outcome::Declined;
      return result;
    }
    result.text = std::move(*text);
    if (seen.text == result.text) {
      result.outcome = NoteRewrite::Outcome::Saved;
      return result;
    }
    if (!seen.text.has_value()) {
      std::filesystem::create_directories(note.parent_path(), result.error);
      if (result.error) {
        return result;
      }
    }
    const project::FileWriteGate::Result written = gate.WriteText(note, result.text, seen.Expectation());
    result.error = written.error;
    if (written.ok) {
      result.outcome = NoteRewrite::Outcome::Saved;
      return result;
    }
    if (!ChangedMeanwhile(written.error)) {
      return result;
    }
  }
  return result;
}

}
